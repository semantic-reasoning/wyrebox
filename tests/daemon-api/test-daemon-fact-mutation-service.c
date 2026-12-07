#include "wyrebox-daemon-fact-mutation-service.h"
#include "wyrebox-daemon-audit-payload.h"
#include "wyrebox-daemon-mailbox-catalog-duckdb.h"
#include "wyrebox-daemon-mailbox-identity-adoption.h"
#include "wyrebox-derived-view-membership-changed-payload.h"
#include "wyrebox-duckdb-shared.h"
#include "wyrebox-journal-reader.h"
#include "wyrebox-local-object-store.h"
#include "wyrebox-mailbox-identity-minter.h"
#include "wyrebox-schema-metadata-store.h"
#include "wyrebox-schema-migration.h"

#include <duckdb.h>
#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>

static void
remove_tree (const char *path)
{
    g_autoptr (GDir) dir = NULL;
    const char *entry = NULL;

    dir = g_dir_open (path, 0, NULL);
    if (dir == NULL) {
        (void)g_remove (path);
        return;
    }

    while ((entry = g_dir_read_name (dir)) != NULL) {
        g_autofree char *child = g_build_filename (path, entry, NULL);

        remove_tree (child);
    }

    (void)g_rmdir (path);
}

static void
duckdb_result_clear (duckdb_result *result)
{
    duckdb_destroy_result (result);
}

/* *INDENT-OFF* */
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (duckdb_result, duckdb_result_clear)
/* *INDENT-ON* */

typedef struct
{
    duckdb_database database;
    duckdb_connection connection;
} TestDuckdbFixture;

static char *
create_catalog_path (void)
{
    g_autofree char *dir = NULL;
    g_autofree char *path = NULL;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (WyreboxSchemaMigration) migration = NULL;

    dir = g_dir_make_tmp ("wyrebox-fact-mutation-service-catalog-XXXXXX",
            &error);
    g_assert_no_error (error);
    g_assert_nonnull (dir);

    path = g_build_filename (dir, "catalog.duckdb", NULL);
    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);

    migration = wyrebox_schema_migration_new ();
    g_assert_true (wyrebox_schema_migration_run_store_to_current (migration,
        store, FALSE, &error));
    g_assert_no_error (error);

    return g_steal_pointer (&path);
}

static char *
create_unmigrated_catalog_path (void)
{
    g_autofree char *dir = NULL;
    g_autofree char *path = NULL;
    g_autoptr (GError) error = NULL;

    dir = g_dir_make_tmp ("wyrebox-fact-mutation-service-catalog-XXXXXX",
            &error);
    g_assert_no_error (error);
    g_assert_nonnull (dir);

    path = g_build_filename (dir, "catalog.duckdb", NULL);
    return g_steal_pointer (&path);
}

static void
open_duckdb_fixture (const char *path, TestDuckdbFixture *fixture)
{
    g_autoptr (GError) error = NULL;

    /* Shared, so the catalog can be read while a service holds it open. */
    g_assert_true (wyrebox_duckdb_open_shared (path, &fixture->database,
        &error));
    g_assert_no_error (error);
    g_assert_cmpint (duckdb_connect (fixture->database, &fixture->connection),
        ==, DuckDBSuccess);
}

static void
close_duckdb_fixture (TestDuckdbFixture *fixture)
{
    if (fixture->connection != NULL)
        duckdb_disconnect (&fixture->connection);
    if (fixture->database != NULL)
        duckdb_close (&fixture->database);
}

static void
execute_sql (duckdb_connection connection, const char *sql)
{
    g_auto (duckdb_result) result = { 0 };

    g_assert_cmpint (duckdb_query (connection, sql, &result), ==,
        DuckDBSuccess);
}

static guint64
query_uint64 (duckdb_connection connection, const char *sql)
{
    g_auto (duckdb_result) result = { 0 };

    g_assert_cmpint (duckdb_query (connection, sql, &result), ==,
        DuckDBSuccess);
    g_assert_cmpuint (duckdb_column_count (&result), ==, 1);
    g_assert_cmpuint (duckdb_row_count (&result), ==, 1);
    g_assert_false (duckdb_value_is_null (&result, 0, 0));

    return (guint64)duckdb_value_uint64 (&result, 0, 0);
}

static void
seed_materialization_catalog (const char *catalog_path, const char *account_id)
{
    TestDuckdbFixture fixture = { 0 };
    g_autofree char *sql = NULL;

    open_duckdb_fixture (catalog_path, &fixture);
    sql = g_strdup_printf ("INSERT INTO accounts (account_id) VALUES ('%s');",
            account_id);
    execute_sql (fixture.connection, sql);
    g_clear_pointer (&sql, g_free);
    sql =
        g_strdup_printf
            ("INSERT INTO messages (message_id, account_id, object_id, "
            "journal_offset, journal_sequence) VALUES "
            "('mail-1', '%s', 'object-1', 1, 1),"
            "('mail-2', '%s', 'object-2', 2, 2);", account_id, account_id);
    execute_sql (fixture.connection, sql);
    g_clear_pointer (&sql, g_free);
    sql = g_strdup_printf (
        "INSERT INTO mailbox_memberships ("
        "membership_id, account_id, mailbox_id, message_id, uid, "
        "internal_date_unix_us, journal_offset, journal_sequence, "
        "journal_item, is_visible) VALUES "
        "('mem-mail-1', '%s', 'mbox-1', 'mail-1', 1, 0, 101, 1, 0, TRUE),"
        "('mem-mail-2', '%s', 'mbox-1', 'mail-2', 2, 0, 102, 1, 0, TRUE);",
        account_id, account_id);
    execute_sql (fixture.connection, sql);
    close_duckdb_fixture (&fixture);
}

static guint64
query_catalog_uint64 (const char *catalog_path, const char *sql)
{
    TestDuckdbFixture fixture = { 0 };
    guint64 value = 0;

    open_duckdb_fixture (catalog_path, &fixture);
    value = query_uint64 (fixture.connection, sql);
    close_duckdb_fixture (&fixture);

    return value;
}

static void
remove_catalog_path (const char *catalog_path)
{
    g_autofree char *catalog_dir = g_path_get_dirname (catalog_path);

    remove_tree (catalog_dir);
}

static void
assert_journal_is_empty (const char *root)
{
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalReader) reader = NULL;
    g_auto (WyreboxJournalRecord) record = { 0 };
    gboolean eof = FALSE;

    reader = wyrebox_journal_reader_new (root, &error);
    g_assert_no_error (error);
    g_assert_false (wyrebox_journal_reader_read_next (reader,
        &record, &eof, &error));
    g_assert_no_error (error);
    g_assert_true (eof);
}

static void
assert_journal_events (const char *root,
    const WyreboxJournalEventType *event_types, guint n_event_types,
    WyreboxDaemonAuditPayload *out_audit)
{
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalReader) reader = NULL;
    gboolean eof = FALSE;

    reader = wyrebox_journal_reader_new (root, &error);
    g_assert_no_error (error);

    for (guint i = 0; i < n_event_types; i++) {
        g_auto (WyreboxJournalRecord) record = { 0 };

        g_assert_true (wyrebox_journal_reader_read_next (reader,
            &record, &eof, &error));
        g_assert_no_error (error);
        g_assert_false (eof);
        g_assert_cmpint (record.event_type, ==, event_types[i]);
        g_assert_cmpuint (record.sequence, ==, i + 1);

        if (record.event_type == WYREBOX_JOURNAL_EVENT_DAEMON_AUDIT_RECORDED &&
            out_audit != NULL) {
            g_assert_true (wyrebox_daemon_audit_payload_decode (record.payload,
                out_audit, &error));
            g_assert_no_error (error);
        }
    }

    g_auto (WyreboxJournalRecord) record = { 0 };
    g_assert_false (wyrebox_journal_reader_read_next (reader,
        &record, &eof, &error));
    g_assert_no_error (error);
    g_assert_true (eof);
}

static void
assert_journal_events_from_sequence (const char *root,
    guint64 first_sequence, const WyreboxJournalEventType *event_types,
    guint n_event_types,
    WyreboxDerivedViewMembershipChangedPayload *out_membership_change)
{
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalReader) reader = NULL;
    g_auto (WyreboxJournalRecord) current = { 0 };
    gboolean eof = FALSE;

    reader = wyrebox_journal_reader_new (root, &error);
    g_assert_no_error (error);

    for (;;) {
        g_assert_true (wyrebox_journal_reader_read_next (reader,
            &current, &eof, &error));
        g_assert_no_error (error);
        g_assert_false (eof);

        if (current.sequence >= first_sequence)
            break;

        wyrebox_journal_record_clear (&current);
    }

    for (guint i = 0; i < n_event_types; i++) {
        g_auto (WyreboxJournalRecord) record = { 0 };
        WyreboxJournalRecord *record_to_assert = NULL;

        if (i == 0) {
            record_to_assert = &current;
        } else {
            g_assert_true (wyrebox_journal_reader_read_next (reader,
                &record, &eof, &error));
            g_assert_no_error (error);
            g_assert_false (eof);
            record_to_assert = &record;
        }

        g_assert_cmpint (record_to_assert->event_type, ==, event_types[i]);
        g_assert_cmpuint (record_to_assert->sequence, ==, first_sequence + i);

        if (record_to_assert->event_type ==
            WYREBOX_JOURNAL_EVENT_DERIVED_VIEW_MEMBERSHIP_CHANGED &&
            out_membership_change != NULL) {
            g_assert_true (
                wyrebox_derived_view_membership_changed_payload_decode
                    (record_to_assert->payload, out_membership_change, &error));
            g_assert_no_error (error);
        }
    }

    g_auto (WyreboxJournalRecord) record = { 0 };
    g_assert_false (wyrebox_journal_reader_read_next (reader,
        &record, &eof, &error));
    g_assert_no_error (error);
    g_assert_true (eof);
}

static guint64
count_journal_event_type (const char *root, WyreboxJournalEventType event_type)
{
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalReader) reader = NULL;
    guint64 count = 0;
    gboolean eof = FALSE;

    reader = wyrebox_journal_reader_new (root, &error);
    g_assert_no_error (error);

    for (;;) {
        g_auto (WyreboxJournalRecord) record = { 0 };

        if (!wyrebox_journal_reader_read_next (reader, &record, &eof, &error)) {
            g_assert_no_error (error);
            g_assert_true (eof);
            break;
        }

        g_assert_no_error (error);
        g_assert_false (eof);
        if (record.event_type == event_type)
            count++;
    }

    return count;
}

static void
append_fact_journal_record (WyreboxJournalWriter *writer,
    WyreboxDaemonFactMutationKind mutation_kind,
    const char *scope_id, const char *message_id, guint64 *out_sequence)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonFactMutationRequest) mutation = { 0 };
    guint64 journal_offset = 0;

    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&mutation,
        mutation_kind,
        "project_keyword", scope_id,
        (const char *[]) { message_id, "view-projects", NULL }, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_fact_mutation_request_append_journal
            (&mutation, writer, &journal_offset, out_sequence, &error));
    g_assert_no_error (error);
}

static void
append_fact_journal_record_for_view (WyreboxJournalWriter *writer,
    WyreboxDaemonFactMutationKind mutation_kind,
    const char *scope_id, const char *message_id, const char *view_id,
    guint64 *out_sequence)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonFactMutationRequest) mutation = { 0 };
    guint64 journal_offset = 0;

    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&mutation,
        mutation_kind,
        "project_keyword", scope_id,
        (const char *[]) { message_id, view_id, NULL }, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_fact_mutation_request_append_journal
            (&mutation, writer, &journal_offset, out_sequence, &error));
    g_assert_no_error (error);
}

#define VIEW_GUID(n) "01890a5d-ac96-7000-8000-00000000000" # n

static gchar *
generate_view_guid (gpointer user_data, GError **error)
{
    gint *counter = user_data;
    gint value = g_atomic_int_add (counter, 1) + 1;

    (void)error;
    return g_strdup_printf ("01890a5d-ac96-7000-8000-%012x", value);
}

/*
 * What wyreboxd must install before it configures the fact-mutation view
 * path (#412): a minter and a delivery materialization, so the service gives
 * each view its mailbox identity under the materialization lock.
 */
typedef struct
{
    char *object_root;
    gint guid_counter;
    WyreboxLocalObjectStore *object_store;
    WyreboxDaemonDeliveryMaterialization *materialization;
    WyreboxMailboxIdentityMinter *minter;
} ViewMinting;

static void
view_minting_free (ViewMinting *minting)
{
    g_clear_object (&minting->minter);
    if (minting->materialization != NULL)
        wyrebox_daemon_delivery_materialization_stop (minting->materialization);
    g_clear_object (&minting->materialization);
    g_clear_object (&minting->object_store);
    remove_tree (minting->object_root);
    g_free (minting->object_root);
    g_free (minting);
}

/* *INDENT-OFF* */
G_DEFINE_AUTOPTR_CLEANUP_FUNC (ViewMinting, view_minting_free)
/* *INDENT-ON* */

static ViewMinting *
view_minting_install (WyreboxDaemonFactMutationService *service,
    WyreboxJournalWriter *writer, const char *journal_root,
    const char *catalog_path)
{
    g_autoptr (GError) error = NULL;
    ViewMinting *minting = g_new0 (ViewMinting, 1);

    minting->object_root = g_dir_make_tmp ("wyrebox-view-minting-XXXXXX",
            &error);
    g_assert_no_error (error);
    minting->object_store = wyrebox_local_object_store_new (
        minting->object_root, &error);
    g_assert_no_error (error);
    minting->materialization = wyrebox_daemon_delivery_materialization_new (
        catalog_path, journal_root, writer, minting->object_store, &error);
    g_assert_no_error (error);
    minting->minter = wyrebox_mailbox_identity_minter_new (journal_root,
            writer, generate_view_guid, &minting->guid_counter, NULL, &error);
    g_assert_no_error (error);
    wyrebox_daemon_fact_mutation_service_set_view_identity (service,
        minting->materialization,
        wyrebox_daemon_mailbox_identity_mint_derived_view,
        g_object_ref (minting->minter), g_object_unref);

    return minting;
}

/*
 * Returns the GUID of the Projects view's identity row, which the service
 * wrote with the view.
 */
static char *
projects_identity (const char *catalog_path, const char *account_id)
{
    TestDuckdbFixture fixture = { 0 };
    g_auto (duckdb_result) result = { 0 };
    g_autofree char *sql = g_strdup_printf (
        "SELECT mailbox_guid FROM mailbox_identities "
        "WHERE account_id = '%s' AND namespace_kind = 'derived_view' "
        "AND namespace_id = 'view-projects';", account_id);
    char *stored = NULL;
    char *guid = NULL;

    open_duckdb_fixture (catalog_path, &fixture);
    g_assert_cmpint (duckdb_query (fixture.connection, sql, &result), ==,
        DuckDBSuccess);
    g_assert_cmpuint (duckdb_row_count (&result), ==, 1);
    stored = duckdb_value_varchar (&result, 0, 0);
    guid = g_strdup (stored);
    duckdb_free (stored);
    duckdb_destroy_result (&result);
    close_duckdb_fixture (&fixture);

    return guid;
}

static void
assert_select_projects (const char *catalog_path,
    const char *account_id,
    guint64 expected_message_count,
    guint64 expected_uid_next, guint64 *out_uid_validity)
{
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) catalog = NULL;
    g_auto (WyreboxDaemonMailboxSelectRequest) request = { 0 };
    g_auto (WyreboxDaemonMailboxSelectResult) result = { 0 };
    g_autofree char *guid = projects_identity (catalog_path, account_id);

    catalog = wyrebox_daemon_mailbox_catalog_duckdb_new (catalog_path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (catalog);
    g_assert_true (wyrebox_daemon_mailbox_select_request_init (&request,
        account_id, NULL, "Projects", &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_mailbox_catalog_duckdb_select (NULL, &request,
        &result, catalog, &error));
    g_assert_no_error (error);
    g_assert_cmpint (result.kind, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL);
    g_assert_cmpstr (result.mailbox_id, ==, "view-projects");
    g_assert_cmpstr (result.mailbox_name, ==, "Projects");
    g_assert_cmpstr (result.mailbox_guid, ==, guid);
    g_assert_cmpuint (result.message_count, ==, expected_message_count);
    g_assert_cmpuint (result.uid_next, ==, expected_uid_next);
    g_assert_cmpuint (result.uid_validity, !=, 0);

    if (out_uid_validity != NULL)
        *out_uid_validity = result.uid_validity;
}

static void
test_fact_mutation_service_handles_request (void)
{
    const char *args[] = { "mail-1", "project-a", NULL };
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxJournalReader) reader = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_auto (WyreboxDaemonRequestIdentity) identity = { 0 };
    g_auto (WyreboxDaemonFactMutationRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    g_auto (WyreboxJournalRecord) record = { 0 };
    g_auto (WyreboxJournalRecord) audit_record = { 0 };
    g_auto (WyreboxDaemonAuditPayload) audit = { 0 };
    gboolean eof = FALSE;

    g_assert_nonnull (root);

    g_assert_true (wyrebox_daemon_request_identity_init (&identity,
        "request-1",
        "trusted-tool", "account-1", "fact-importer", "correlation-1",
        &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&request,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "project_mention", "account-1", args, &error));
    g_assert_no_error (error);

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_fact_mutation_service_handle_identity (
            service,
            &identity, &request, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_SUCCESS);
    g_assert_cmpstr (frame.request_id, ==, "request-1");
    g_assert_cmpstr (frame.correlation_id, ==, "correlation-1");
    g_assert_cmpstr (frame.success.durable_marker, ==, "journal:0:1");
    g_assert_cmpuint (frame.success.journal_offset, ==, 0);
    g_assert_cmpuint (frame.success.journal_sequence, ==, 1);

    reader = wyrebox_journal_reader_new (root, &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_journal_reader_read_next (reader,
        &record, &eof, &error));
    g_assert_no_error (error);
    g_assert_false (eof);
    g_assert_cmpint (record.event_type, ==,
        WYREBOX_JOURNAL_EVENT_FACT_INSERTED);
    g_assert_cmpuint (record.sequence, ==, 1);

    g_assert_true (wyrebox_journal_reader_read_next (reader,
        &audit_record, &eof, &error));
    g_assert_no_error (error);
    g_assert_false (eof);
    g_assert_cmpint (audit_record.event_type, ==,
        WYREBOX_JOURNAL_EVENT_DAEMON_AUDIT_RECORDED);
    g_assert_cmpuint (audit_record.sequence, ==, 2);
    g_assert_true (wyrebox_daemon_audit_payload_decode (audit_record.payload,
        &audit, &error));
    g_assert_no_error (error);
    g_assert_cmpint (audit.operation, ==,
        WYREBOX_DAEMON_AUDIT_OPERATION_SINGLE_FACT_MUTATION);
    g_assert_cmpint (audit.outcome, ==, WYREBOX_DAEMON_AUDIT_OUTCOME_SUCCESS);
    g_assert_cmpstr (audit.request_id, ==, "request-1");
    g_assert_cmpstr (audit.correlation_id, ==, "correlation-1");
    g_assert_cmpstr (audit.caller_identity, ==, "trusted-tool");
    g_assert_cmpstr (audit.account_identity, ==, "account-1");
    g_assert_cmpstr (audit.tool_identity, ==, "fact-importer");
    g_assert_cmpstr (audit.scope_id, ==, "account-1");
    g_assert_cmpuint (audit.mutation_count, ==, 1);
    g_assert_cmpstr (audit.predicate_id, ==, "project_mention");
    g_assert_cmpuint (audit.final_journal_offset, ==,
        frame.success.journal_offset);
    g_assert_cmpuint (audit.final_journal_sequence, ==,
        frame.success.journal_sequence);

    wyrebox_journal_record_clear (&record);
    g_assert_false (wyrebox_journal_reader_read_next (reader,
        &record, &eof, &error));
    g_assert_no_error (error);
    g_assert_true (eof);

    remove_tree (root);
}

static void
test_fact_mutation_service_rejects_identity_without_caller (void)
{
    const char *args[] = { "mail-1", NULL };
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_auto (WyreboxDaemonRequestIdentity) identity = { 0 };
    g_auto (WyreboxDaemonFactMutationRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };

    g_assert_nonnull (root);

    g_assert_true (wyrebox_daemon_request_identity_init (&identity,
        "request-1", NULL, "account-1", "fact-importer", NULL, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&request,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "project_mention", "account-1", args, &error));
    g_assert_no_error (error);

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);

    g_assert_false (wyrebox_daemon_fact_mutation_service_handle_identity (
            service,
            &identity, &request, &frame, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_NONE);

    assert_journal_is_empty (root);
    remove_tree (root);
}

static void
test_fact_mutation_service_rejects_unauthorized_identity (void)
{
    const char *args[] = { "mail-1", NULL };
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_auto (WyreboxDaemonRequestIdentity) identity = { 0 };
    g_auto (WyreboxDaemonFactMutationRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };

    g_assert_nonnull (root);

    g_assert_true (wyrebox_daemon_request_identity_init (&identity,
        "request-1", "dovecot", "account-1", "fact-importer", NULL, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&request,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "project_mention", "account-1", args, &error));
    g_assert_no_error (error);

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);

    g_assert_false (wyrebox_daemon_fact_mutation_service_handle_identity (
            service,
            &identity, &request, &frame, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_NONE);

    assert_journal_is_empty (root);
    remove_tree (root);
}

static void
assert_fact_mutation_service_rejects_caller (const char *caller_identity)
{
    const char *args[] = { "mail-1", NULL };
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_auto (WyreboxDaemonRequestIdentity) identity = { 0 };
    g_auto (WyreboxDaemonFactMutationRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };

    g_assert_nonnull (root);

    g_assert_true (wyrebox_daemon_request_identity_init (&identity,
        "request-1",
        caller_identity, "account-1", "fact-importer", NULL, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&request,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "project_mention", "account-1", args, &error));
    g_assert_no_error (error);

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);

    g_assert_false (wyrebox_daemon_fact_mutation_service_handle_identity (
            service,
            &identity, &request, &frame, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_NONE);

    assert_journal_is_empty (root);
    remove_tree (root);
}

static void
test_fact_mutation_service_rejects_legacy_skill_identity (void)
{
    assert_fact_mutation_service_rejects_caller ("skill");
}

static void
test_fact_mutation_service_rejects_admin_cli_identity (void)
{
    assert_fact_mutation_service_rejects_caller ("admin-cli");
}

static void
test_fact_mutation_service_rejects_identity_without_account_scope (void)
{
    const char *args[] = { "mail-1", NULL };
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_auto (WyreboxDaemonRequestIdentity) identity = { 0 };
    g_auto (WyreboxDaemonFactMutationRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };

    g_assert_nonnull (root);

    g_assert_true (wyrebox_daemon_request_identity_init (&identity,
        "request-1", "trusted-tool", NULL, "fact-importer", NULL, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&request,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "project_mention", "account-1", args, &error));
    g_assert_no_error (error);

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);

    g_assert_false (wyrebox_daemon_fact_mutation_service_handle_identity (
            service,
            &identity, &request, &frame, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_NONE);

    assert_journal_is_empty (root);
    remove_tree (root);
}

static void
test_fact_mutation_service_rejects_mismatched_account_scope (void)
{
    const char *args[] = { "mail-1", NULL };
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_auto (WyreboxDaemonRequestIdentity) identity = { 0 };
    g_auto (WyreboxDaemonFactMutationRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };

    g_assert_nonnull (root);

    g_assert_true (wyrebox_daemon_request_identity_init (&identity,
        "request-1", "trusted-tool", "account-2", "fact-importer", NULL,
        &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&request,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "project_mention", "account-1", args, &error));
    g_assert_no_error (error);

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);

    g_assert_false (wyrebox_daemon_fact_mutation_service_handle_identity (
            service,
            &identity, &request, &frame, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_NONE);

    assert_journal_is_empty (root);
    remove_tree (root);
}

static void
test_fact_mutation_service_rejects_null_identity_request (void)
{
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_auto (WyreboxDaemonRequestIdentity) identity = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };

    g_assert_nonnull (root);

    g_assert_true (wyrebox_daemon_request_identity_init (&identity,
        "request-1", "trusted-tool", "account-1", "fact-importer", NULL,
        &error));
    g_assert_no_error (error);

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);

    g_test_expect_message (NULL, G_LOG_LEVEL_CRITICAL, "*request != NULL*");
    g_assert_false (wyrebox_daemon_fact_mutation_service_handle_identity (
            service,
            &identity, NULL, &frame, &error));
    g_test_assert_expected_messages ();
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_NONE);

    assert_journal_is_empty (root);
    remove_tree (root);
}

static void
test_fact_mutation_service_handles_identity (void)
{
    const char *args[] = { "mail-1", NULL };
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_auto (WyreboxDaemonRequestIdentity) identity = { 0 };
    g_auto (WyreboxDaemonFactMutationRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };

    g_assert_nonnull (root);

    g_assert_true (wyrebox_daemon_request_identity_init (&identity,
        "request-1",
        "trusted-tool", "account-1", "fact-importer", "correlation-1",
        &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&request,
        WYREBOX_DAEMON_FACT_MUTATION_RETRACT,
        "project_mention", "account-1", args, &error));
    g_assert_no_error (error);

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_fact_mutation_service_handle_identity (
            service,
            &identity, &request, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpstr (frame.request_id, ==, "request-1");
    g_assert_cmpstr (frame.correlation_id, ==, "correlation-1");
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_SUCCESS);
    g_assert_cmpstr (frame.success.durable_marker, ==, "journal:0:1");

    remove_tree (root);
}

static void
record_commit (const char *scope_id, gpointer user_data)
{
    g_ptr_array_add (user_data, g_strdup (scope_id));
}

static void
test_fact_mutation_service_runs_commit_hook (void)
{
    const char *args[] = { "mail-1", NULL };
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_autoptr (GPtrArray) commits = g_ptr_array_new_with_free_func (g_free);
    g_auto (WyreboxDaemonRequestIdentity) identity = { 0 };
    g_auto (WyreboxDaemonRequestIdentity) denied = { 0 };
    g_auto (WyreboxDaemonFactMutationRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    g_auto (WyreboxDaemonResponseFrame) denied_frame = { 0 };

    g_assert_true (wyrebox_daemon_request_identity_init (&identity,
        "request-1", "trusted-tool", "account-1", "fact-importer",
        "correlation-1", &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_request_identity_init (&denied,
        "request-2", "trusted-tool", "account-2", "fact-importer",
        "correlation-2", &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&request,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT, "project_mention", "account-1",
        args, &error));
    g_assert_no_error (error);

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    wyrebox_daemon_fact_mutation_service_set_commit_hook (service,
        record_commit, g_ptr_array_ref (commits),
        (GDestroyNotify)g_ptr_array_unref);

    g_assert_false (wyrebox_daemon_fact_mutation_service_handle_identity (
            service, &denied, &request, &denied_frame, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_clear_error (&error);
    g_assert_cmpuint (commits->len, ==, 0);

    g_assert_true (wyrebox_daemon_fact_mutation_service_handle_identity (
            service, &identity, &request, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (commits->len, ==, 1);
    g_assert_cmpstr (g_ptr_array_index (commits, 0), ==, "account-1");

    g_clear_object (&service);
    remove_tree (root);
}

static void
test_fact_mutation_service_catches_up_configured_wirelog_view (void)
{
    const WyreboxJournalEventType expected[] = {
        WYREBOX_JOURNAL_EVENT_FACT_INSERTED,
        WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED,
        WYREBOX_JOURNAL_EVENT_DERIVED_VIEW_MEMBERSHIP_CHANGED,
    };
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autofree char *catalog_path = create_catalog_path ();
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_autoptr (ViewMinting) minting = NULL;
    guint64 fact_sequence = 0;
    guint64 uid_validity = 0;

    g_assert_nonnull (root);
    seed_materialization_catalog (catalog_path, "account-1");
    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    append_fact_journal_record (writer, WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "account-1", "mail-1", &fact_sequence);
    g_assert_cmpuint (fact_sequence, ==, 1);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);
    minting = view_minting_install (service, writer, root, catalog_path);
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_configure_wirelog_derived_view
            (service, root, catalog_path, &error));
    g_assert_no_error (error);

    g_assert_true
        (wyrebox_daemon_fact_mutation_service_catch_up_wirelog_derived_view
            (service, "account-1", &error));
    g_assert_no_error (error);

    assert_journal_events (root, expected, G_N_ELEMENTS (expected), NULL);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships "
        "WHERE account_id = 'account-1' "
        "AND view_id = 'view-projects' "
        "AND message_id = 'mail-1' AND is_visible = TRUE;"), ==, 1);
    assert_select_projects (catalog_path, "account-1", 1, 2, &uid_validity);
    g_assert_cmpuint (uid_validity, !=, 0);

    g_clear_object (&service);
    g_clear_pointer (&minting, view_minting_free);
    remove_tree (root);
    remove_catalog_path (catalog_path);
}

static void
test_fact_mutation_service_materializes_registered_wirelog_views (void)
{
    const WyreboxJournalEventType expected[] = {
        WYREBOX_JOURNAL_EVENT_FACT_INSERTED,
        WYREBOX_JOURNAL_EVENT_FACT_INSERTED,
        WYREBOX_JOURNAL_EVENT_DERIVED_VIEW_MEMBERSHIP_CHANGED,
        WYREBOX_JOURNAL_EVENT_DERIVED_VIEW_MEMBERSHIP_CHANGED,
    };
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autofree char *catalog_path = create_catalog_path ();
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    guint64 sequence = 0;

    g_assert_nonnull (root);
    seed_materialization_catalog (catalog_path, "account-1");
    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    append_fact_journal_record (writer, WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "account-1", "mail-1", &sequence);
    append_fact_journal_record_for_view (writer,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "account-1", "mail-2", "view-important", &sequence);
    g_assert_cmpuint (sequence, ==, 2);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_configure_wirelog_derived_view
            (service, root, catalog_path, &error));
    g_assert_no_error (error);
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_register_wirelog_derived_view
            (service, "view-important", "Important", "wirelog:important",
        ".decl project_keyword(message_id: symbol, view_id: symbol)\n"
        ".decl show_in_virtual_folder(view_id: symbol, message_id: symbol)\n"
        "show_in_virtual_folder(\"view-important\", message_id) :- "
        "project_keyword(message_id, \"view-important\").\n",
        "show_in_virtual_folder", &error));
    g_assert_no_error (error);

    g_assert_true
        (wyrebox_daemon_fact_mutation_service_catch_up_wirelog_derived_view
            (service, "account-1", &error));
    g_assert_no_error (error);

    assert_journal_events (root, expected, G_N_ELEMENTS (expected), NULL);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_views "
        "WHERE account_id = 'account-1' "
        "AND view_id = 'view-projects';"), ==, 1);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_views "
        "WHERE account_id = 'account-1' "
        "AND view_id = 'view-important';"), ==, 1);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships "
        "WHERE account_id = 'account-1' "
        "AND view_id = 'view-projects' "
        "AND message_id = 'mail-1' AND is_visible = TRUE;"), ==, 1);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships "
        "WHERE account_id = 'account-1' "
        "AND view_id = 'view-important' "
        "AND message_id = 'mail-2' AND is_visible = TRUE;"), ==, 1);

    remove_tree (root);
    remove_catalog_path (catalog_path);
}

static void
test_fact_mutation_service_skips_disabled_wirelog_views (void)
{
    const WyreboxJournalEventType expected[] = {
        WYREBOX_JOURNAL_EVENT_FACT_INSERTED,
    };
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autofree char *catalog_path = create_catalog_path ();
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    guint64 sequence = 0;

    g_assert_nonnull (root);
    seed_materialization_catalog (catalog_path, "account-1");
    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    append_fact_journal_record_for_view (writer,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "account-1", "mail-1", "view-important", &sequence);
    g_assert_cmpuint (sequence, ==, 1);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_configure_wirelog_derived_view
            (service, root, catalog_path, &error));
    g_assert_no_error (error);
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_register_wirelog_derived_view
            (service, "view-important", "Important", "wirelog:important",
        ".decl project_keyword(message_id: symbol, view_id: symbol)\n"
        ".decl show_in_virtual_folder(view_id: symbol, message_id: symbol)\n"
        "show_in_virtual_folder(\"view-important\", message_id) :- "
        "project_keyword(message_id, \"view-important\").\n",
        "show_in_virtual_folder", &error));
    g_assert_no_error (error);
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_disable_wirelog_derived_view
            (service, "view-important", &error));
    g_assert_no_error (error);

    g_assert_true
        (wyrebox_daemon_fact_mutation_service_catch_up_wirelog_derived_view
            (service, "account-1", &error));
    g_assert_no_error (error);

    assert_journal_events (root, expected, G_N_ELEMENTS (expected), NULL);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_views "
        "WHERE account_id = 'account-1' "
        "AND view_id = 'view-important';"), ==, 0);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships "
        "WHERE account_id = 'account-1' "
        "AND view_id = 'view-important' "
        "AND message_id = 'mail-1' AND is_visible = TRUE;"), ==, 0);

    remove_tree (root);
    remove_catalog_path (catalog_path);
}

static void
test_derived_view_catalog_rejects_invalid_definition (void)
{
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;

    g_assert_nonnull (root);
    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);

    g_assert_false
        (wyrebox_daemon_fact_mutation_service_register_wirelog_derived_view
            (service, "", "Important", "wirelog:important",
        ".decl project_keyword(message_id: symbol, view_id: symbol)\n"
        ".decl show_in_virtual_folder(view_id: symbol, message_id: symbol)\n"
        "show_in_virtual_folder(\"view-important\", message_id) :- "
        "project_keyword(message_id, \"view-important\").\n",
        "show_in_virtual_folder", &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error (&error);

    g_assert_false
        (wyrebox_daemon_fact_mutation_service_register_wirelog_derived_view
            (service, "view-important", "", "wirelog:important",
        ".decl project_keyword(message_id: symbol, view_id: symbol)\n"
        ".decl show_in_virtual_folder(view_id: symbol, message_id: symbol)\n"
        "show_in_virtual_folder(\"view-important\", message_id) :- "
        "project_keyword(message_id, \"view-important\").\n",
        "show_in_virtual_folder", &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);

    remove_tree (root);
}

static void
test_fact_mutation_service_catch_up_is_idempotent (void)
{
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autofree char *catalog_path = create_catalog_path ();
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_autoptr (ViewMinting) minting = NULL;
    guint64 fact_sequence = 0;
    guint64 first_uid_validity = 0;
    guint64 second_uid_validity = 0;

    g_assert_nonnull (root);
    seed_materialization_catalog (catalog_path, "account-1");
    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    append_fact_journal_record (writer, WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "account-1", "mail-1", &fact_sequence);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);
    minting = view_minting_install (service, writer, root, catalog_path);
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_configure_wirelog_derived_view
            (service, root, catalog_path, &error));
    g_assert_no_error (error);

    g_assert_true
        (wyrebox_daemon_fact_mutation_service_catch_up_wirelog_derived_view
            (service, "account-1", &error));
    g_assert_no_error (error);
    assert_select_projects (catalog_path, "account-1", 1, 2,
        &first_uid_validity);
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_catch_up_wirelog_derived_view
            (service, "account-1", &error));
    g_assert_no_error (error);
    assert_select_projects (catalog_path, "account-1", 1, 2,
        &second_uid_validity);

    g_assert_cmpuint (first_uid_validity, ==, second_uid_validity);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships "
        "WHERE account_id = 'account-1' "
        "AND view_id = 'view-projects' "
        "AND message_id = 'mail-1' AND is_visible = TRUE;"), ==, 1);
    g_assert_cmpuint (count_journal_event_type (root,
        WYREBOX_JOURNAL_EVENT_DERIVED_VIEW_MEMBERSHIP_CHANGED), ==, 1);

    g_clear_object (&service);
    g_clear_pointer (&minting, view_minting_free);
    remove_tree (root);
    remove_catalog_path (catalog_path);
}

static void
test_fact_mutation_service_catch_up_applies_retract_history (void)
{
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autofree char *catalog_path = create_catalog_path ();
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_autoptr (ViewMinting) minting = NULL;
    guint64 sequence = 0;
    guint64 insert_uid_validity = 0;
    guint64 retract_uid_validity = 0;

    g_assert_nonnull (root);
    seed_materialization_catalog (catalog_path, "account-1");
    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);
    minting = view_minting_install (service, writer, root, catalog_path);
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_configure_wirelog_derived_view
            (service, root, catalog_path, &error));
    g_assert_no_error (error);

    append_fact_journal_record (writer, WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "account-1", "mail-1", &sequence);
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_catch_up_wirelog_derived_view
            (service, "account-1", &error));
    g_assert_no_error (error);
    assert_select_projects (catalog_path, "account-1", 1, 2,
        &insert_uid_validity);

    append_fact_journal_record (writer, WYREBOX_DAEMON_FACT_MUTATION_RETRACT,
        "account-1", "mail-1", &sequence);
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_catch_up_wirelog_derived_view
            (service, "account-1", &error));
    g_assert_no_error (error);

    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships "
        "WHERE account_id = 'account-1' "
        "AND view_id = 'view-projects' "
        "AND message_id = 'mail-1' AND is_visible = TRUE;"), ==, 0);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships "
        "WHERE account_id = 'account-1' "
        "AND view_id = 'view-projects' "
        "AND message_id = 'mail-1' AND is_visible = FALSE;"), ==, 1);
    assert_select_projects (catalog_path, "account-1", 0, 2,
        &retract_uid_validity);
    g_assert_cmpuint (insert_uid_validity, ==, retract_uid_validity);

    g_clear_object (&service);
    g_clear_pointer (&minting, view_minting_free);
    remove_tree (root);
    remove_catalog_path (catalog_path);
}

static void
test_fact_mutation_service_catch_up_is_account_scoped (void)
{
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autofree char *catalog_path = create_catalog_path ();
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_autoptr (ViewMinting) minting = NULL;
    guint64 fact_sequence = 0;

    g_assert_nonnull (root);
    seed_materialization_catalog (catalog_path, "account-2");
    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    append_fact_journal_record (writer, WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "account-1", "mail-1", &fact_sequence);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);
    minting = view_minting_install (service, writer, root, catalog_path);
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_configure_wirelog_derived_view
            (service, root, catalog_path, &error));
    g_assert_no_error (error);

    g_assert_true
        (wyrebox_daemon_fact_mutation_service_catch_up_wirelog_derived_view
            (service, "account-2", &error));
    g_assert_no_error (error);

    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships "
        "WHERE account_id = 'account-1';"), ==, 0);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships "
        "WHERE account_id = 'account-2';"), ==, 0);
    assert_select_projects (catalog_path, "account-2", 0, 1, NULL);

    g_clear_object (&service);
    g_clear_pointer (&minting, view_minting_free);
    remove_tree (root);
    remove_catalog_path (catalog_path);
}

static void
test_fact_mutation_service_catch_up_requires_configuration (void)
{
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;

    g_assert_nonnull (root);
    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);

    g_assert_false
        (wyrebox_daemon_fact_mutation_service_catch_up_wirelog_derived_view
            (service, "account-1", &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_assert_nonnull (strstr (error->message, "not configured"));

    remove_tree (root);
}

static void
test_fact_mutation_service_catch_up_requires_scope_id (void)
{
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autofree char *catalog_path = create_catalog_path ();
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;

    g_assert_nonnull (root);
    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_configure_wirelog_derived_view
            (service, root, catalog_path, &error));
    g_assert_no_error (error);

    g_assert_false
        (wyrebox_daemon_fact_mutation_service_catch_up_wirelog_derived_view
            (service, NULL, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error (&error);

    g_assert_false
        (wyrebox_daemon_fact_mutation_service_catch_up_wirelog_derived_view
            (service, "", &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);

    remove_tree (root);
    remove_catalog_path (catalog_path);
}

static void
test_fact_mutation_service_materializes_configured_wirelog_view (void)
{
    const WyreboxJournalEventType expected[] = {
        WYREBOX_JOURNAL_EVENT_FACT_INSERTED,
        WYREBOX_JOURNAL_EVENT_DAEMON_AUDIT_RECORDED,
        WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED,
        WYREBOX_JOURNAL_EVENT_DERIVED_VIEW_MEMBERSHIP_CHANGED,
    };
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autofree char *catalog_path = create_catalog_path ();
    g_autofree char *guid = NULL;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_autoptr (ViewMinting) minting = NULL;
    g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) catalog = NULL;
    g_auto (WyreboxDaemonRequestIdentity) identity = { 0 };
    g_auto (WyreboxDaemonFactMutationRequest) mutation = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    g_auto (WyreboxDaemonMailboxSelectRequest) request = { 0 };
    g_auto (WyreboxDaemonMailboxSelectResult) result = { 0 };

    g_assert_nonnull (root);
    seed_materialization_catalog (catalog_path, "account-1");
    g_assert_true (wyrebox_daemon_request_identity_init (&identity,
        "request-1",
        "trusted-tool", "account-1", "fact-importer", "correlation-1",
        &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&mutation,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "project_keyword", "account-1",
        (const char *[]) { "mail-1", "view-projects", NULL }, &error));
    g_assert_no_error (error);

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);
    minting = view_minting_install (service, writer, root, catalog_path);
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_configure_wirelog_derived_view
            (service, root, catalog_path, &error));
    g_assert_no_error (error);

    g_assert_true (wyrebox_daemon_fact_mutation_service_handle_identity (
            service,
            &identity, &mutation, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_SUCCESS);
    g_assert_cmpstr (frame.success.durable_marker, ==, "journal:0:1");
    assert_journal_events (root, expected, G_N_ELEMENTS (expected), NULL);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships "
        "WHERE account_id = 'account-1' "
        "AND view_id = 'view-projects' " "AND is_visible = TRUE;"), ==, 1);

    guid = projects_identity (catalog_path, "account-1");
    catalog = wyrebox_daemon_mailbox_catalog_duckdb_new (catalog_path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (catalog);
    g_assert_true (wyrebox_daemon_mailbox_select_request_init (&request,
        "account-1", NULL, "Projects", &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_mailbox_catalog_duckdb_select (NULL, &request,
        &result, catalog, &error));
    g_assert_no_error (error);
    g_assert_cmpint (result.kind, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL);
    g_assert_cmpstr (result.mailbox_name, ==, "Projects");
    g_assert_cmpstr (result.mailbox_guid, ==, guid);
    g_assert_cmpuint (result.message_count, ==, 1);
    g_assert_cmpuint (result.uid_next, ==, 2);

    g_clear_object (&service);
    g_clear_pointer (&minting, view_minting_free);
    remove_tree (root);
    remove_catalog_path (catalog_path);
}

static void
test_fact_mutation_service_retracts_materialized_configured_wirelog_view (void)
{
    const WyreboxJournalEventType insert_expected[] = {
        WYREBOX_JOURNAL_EVENT_FACT_INSERTED,
        WYREBOX_JOURNAL_EVENT_DAEMON_AUDIT_RECORDED,
        WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED,
        WYREBOX_JOURNAL_EVENT_DERIVED_VIEW_MEMBERSHIP_CHANGED,
    };
    const WyreboxJournalEventType retract_expected[] = {
        WYREBOX_JOURNAL_EVENT_FACT_RETRACTED,
        WYREBOX_JOURNAL_EVENT_DAEMON_AUDIT_RECORDED,
        WYREBOX_JOURNAL_EVENT_DERIVED_VIEW_MEMBERSHIP_CHANGED,
    };
    const WyreboxJournalEventType repeated_retract_expected[] = {
        WYREBOX_JOURNAL_EVENT_FACT_RETRACTED,
        WYREBOX_JOURNAL_EVENT_DAEMON_AUDIT_RECORDED,
    };
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autofree char *catalog_path = create_catalog_path ();
    g_autofree char *guid = NULL;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_autoptr (ViewMinting) minting = NULL;
    g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) catalog = NULL;
    g_auto (WyreboxDaemonRequestIdentity) insert_identity = { 0 };
    g_auto (WyreboxDaemonRequestIdentity) retract_identity = { 0 };
    g_auto (WyreboxDaemonRequestIdentity) repeated_retract_identity = { 0 };
    g_auto (WyreboxDaemonFactMutationRequest) insert_mutation = { 0 };
    g_auto (WyreboxDaemonFactMutationRequest) retract_mutation = { 0 };
    g_auto (WyreboxDaemonResponseFrame) insert_frame = { 0 };
    g_auto (WyreboxDaemonResponseFrame) retract_frame = { 0 };
    g_auto (WyreboxDaemonResponseFrame) repeated_retract_frame = { 0 };
    g_auto (WyreboxDaemonMailboxSelectRequest) select_request = { 0 };
    g_auto (WyreboxDaemonMailboxSelectResult) insert_result = { 0 };
    g_auto (WyreboxDaemonMailboxSelectResult) retract_result = { 0 };
    g_auto (WyreboxDaemonMailboxSelectResult) repeated_retract_result = { 0 };
    g_auto (WyreboxDerivedViewMembershipChangedPayload) insert_change = { 0 };
    g_auto (WyreboxDerivedViewMembershipChangedPayload) retract_change = { 0 };
    guint64 insert_uid_validity = 0;
    guint64 insert_uid_next = 0;

    g_assert_nonnull (root);
    seed_materialization_catalog (catalog_path, "account-1");
    g_assert_true (wyrebox_daemon_request_identity_init (&insert_identity,
        "request-insert",
        "trusted-tool", "account-1", "fact-importer", "correlation-1",
        &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_request_identity_init (&retract_identity,
        "request-retract",
        "trusted-tool", "account-1", "fact-importer", "correlation-2",
        &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_request_identity_init
            (&repeated_retract_identity, "request-retract-again",
        "trusted-tool", "account-1", "fact-importer", "correlation-3",
        &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&insert_mutation,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "project_keyword", "account-1",
        (const char *[]) { "mail-1", "view-projects", NULL }, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&retract_mutation,
        WYREBOX_DAEMON_FACT_MUTATION_RETRACT,
        "project_keyword", "account-1",
        (const char *[]) { "mail-1", "view-projects", NULL }, &error));
    g_assert_no_error (error);

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);
    minting = view_minting_install (service, writer, root, catalog_path);
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_configure_wirelog_derived_view
            (service, root, catalog_path, &error));
    g_assert_no_error (error);

    g_assert_true (wyrebox_daemon_fact_mutation_service_handle_identity (
            service,
            &insert_identity, &insert_mutation, &insert_frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (insert_frame.kind, ==,
        WYREBOX_DAEMON_RESPONSE_FRAME_SUCCESS);
    assert_journal_events_from_sequence (root, 1, insert_expected,
        G_N_ELEMENTS (insert_expected), &insert_change);
    g_assert_cmpstr (insert_change.account_id, ==, "account-1");
    g_assert_cmpstr (insert_change.view_id, ==, "view-projects");
    g_assert_cmpstr (insert_change.message_id, ==, "mail-1");
    g_assert_true (insert_change.is_visible);
    g_assert_cmpuint (insert_change.uid, ==, 1);
    g_assert_cmpuint (insert_change.uidvalidity, !=, 0);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships "
        "WHERE account_id = 'account-1' "
        "AND view_id = 'view-projects' "
        "AND message_id = 'mail-1' AND is_visible = TRUE;"), ==, 1);

    guid = projects_identity (catalog_path, "account-1");
    catalog = wyrebox_daemon_mailbox_catalog_duckdb_new (catalog_path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (catalog);
    g_assert_true (wyrebox_daemon_mailbox_select_request_init (&select_request,
        "account-1", NULL, "Projects", &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_mailbox_catalog_duckdb_select (NULL,
        &select_request, &insert_result, catalog, &error));
    g_assert_no_error (error);
    g_assert_cmpint (insert_result.kind, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL);
    g_assert_cmpstr (insert_result.mailbox_name, ==, "Projects");
    g_assert_cmpstr (insert_result.mailbox_guid, ==, guid);
    g_assert_cmpuint (insert_result.message_count, ==, 1);
    g_assert_cmpuint (insert_result.uid_validity, ==,
        insert_change.uidvalidity);
    g_assert_cmpuint (insert_result.uid_next, ==, 2);
    insert_uid_validity = insert_result.uid_validity;
    insert_uid_next = insert_result.uid_next;
    g_clear_pointer (&catalog, wyrebox_daemon_mailbox_catalog_duckdb_free);

    g_assert_true (wyrebox_daemon_fact_mutation_service_handle_identity (
            service,
            &retract_identity, &retract_mutation, &retract_frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (retract_frame.kind, ==,
        WYREBOX_DAEMON_RESPONSE_FRAME_SUCCESS);
    assert_journal_events_from_sequence (root, 5, retract_expected,
        G_N_ELEMENTS (retract_expected), &retract_change);
    g_assert_cmpstr (retract_change.account_id, ==, "account-1");
    g_assert_cmpstr (retract_change.view_id, ==, "view-projects");
    g_assert_cmpstr (retract_change.message_id, ==, "mail-1");
    g_assert_false (retract_change.is_visible);
    g_assert_cmpstr (retract_change.membership_id, ==,
        insert_change.membership_id);
    g_assert_cmpuint (retract_change.uid, ==, insert_change.uid);
    g_assert_cmpuint (retract_change.uidvalidity, ==,
        insert_change.uidvalidity);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships "
        "WHERE account_id = 'account-1' "
        "AND view_id = 'view-projects' "
        "AND message_id = 'mail-1' AND is_visible = TRUE;"), ==, 0);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships "
        "WHERE account_id = 'account-1' "
        "AND view_id = 'view-projects' "
        "AND message_id = 'mail-1' AND is_visible = FALSE;"), ==, 1);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM messages;"), ==, 2);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_views "
        "WHERE account_id = 'account-1' "
        "AND view_id = 'view-projects' "
        "AND imap_name = 'Projects' "
        "AND is_selectable = TRUE " "AND is_visible = TRUE;"), ==, 1);
    wyrebox_daemon_mailbox_select_result_clear (&insert_result);
    catalog = wyrebox_daemon_mailbox_catalog_duckdb_new (catalog_path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (catalog);
    g_assert_true (wyrebox_daemon_mailbox_catalog_duckdb_select (NULL,
        &select_request, &retract_result, catalog, &error));
    g_assert_no_error (error);
    g_assert_cmpint (retract_result.kind, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL);
    g_assert_cmpstr (retract_result.mailbox_name, ==, "Projects");
    g_assert_cmpstr (retract_result.mailbox_guid, ==, guid);
    g_assert_cmpuint (retract_result.message_count, ==, 0);
    g_assert_cmpuint (retract_result.uid_validity, ==, insert_uid_validity);
    g_assert_cmpuint (retract_result.uid_next, ==, insert_uid_next);
    g_clear_pointer (&catalog, wyrebox_daemon_mailbox_catalog_duckdb_free);

    g_assert_true (wyrebox_daemon_fact_mutation_service_handle_identity (
            service,
            &repeated_retract_identity, &retract_mutation,
            &repeated_retract_frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (repeated_retract_frame.kind, ==,
        WYREBOX_DAEMON_RESPONSE_FRAME_SUCCESS);
    assert_journal_events_from_sequence (root, 8, repeated_retract_expected,
        G_N_ELEMENTS (repeated_retract_expected), NULL);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships "
        "WHERE account_id = 'account-1' "
        "AND view_id = 'view-projects' "
        "AND message_id = 'mail-1' AND is_visible = TRUE;"), ==, 0);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships "
        "WHERE account_id = 'account-1' "
        "AND view_id = 'view-projects' "
        "AND message_id = 'mail-1' AND is_visible = FALSE;"), ==, 1);
    catalog = wyrebox_daemon_mailbox_catalog_duckdb_new (catalog_path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (catalog);
    g_assert_true (wyrebox_daemon_mailbox_catalog_duckdb_select (NULL,
        &select_request, &repeated_retract_result, catalog, &error));
    g_assert_no_error (error);
    g_assert_cmpint (repeated_retract_result.kind, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL);
    g_assert_cmpuint (repeated_retract_result.message_count, ==, 0);
    g_assert_cmpuint (repeated_retract_result.uid_validity, ==,
        insert_uid_validity);
    g_assert_cmpuint (repeated_retract_result.uid_next, ==, insert_uid_next);

    g_clear_object (&service);
    g_clear_pointer (&minting, view_minting_free);
    remove_tree (root);
    remove_catalog_path (catalog_path);
}

static void
test_fact_mutation_service_keeps_success_when_materialization_fails (void)
{
    const WyreboxJournalEventType expected[] = {
        WYREBOX_JOURNAL_EVENT_FACT_INSERTED,
        WYREBOX_JOURNAL_EVENT_DAEMON_AUDIT_RECORDED,
    };
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-fact-mutation-service-XXXXXX", NULL);
    g_autofree char *catalog_path = create_unmigrated_catalog_path ();
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_auto (WyreboxDaemonRequestIdentity) identity = { 0 };
    g_auto (WyreboxDaemonFactMutationRequest) mutation = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    g_auto (WyreboxDaemonAuditPayload) audit = { 0 };

    g_assert_nonnull (root);
    g_assert_true (wyrebox_daemon_request_identity_init (&identity,
        "request-1",
        "trusted-tool", "account-1", "fact-importer", "correlation-1",
        &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&mutation,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "project_keyword", "account-1",
        (const char *[]) { "mail-1", "view-projects", NULL }, &error));
    g_assert_no_error (error);

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_configure_wirelog_derived_view
            (service, root, catalog_path, &error));
    g_assert_no_error (error);

    g_assert_true (wyrebox_daemon_fact_mutation_service_handle_identity (
            service,
            &identity, &mutation, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_SUCCESS);
    g_assert_cmpuint (frame.success.journal_sequence, ==, 1);
    assert_journal_events (root, expected, G_N_ELEMENTS (expected), &audit);
    g_assert_cmpint (audit.operation, ==,
        WYREBOX_DAEMON_AUDIT_OPERATION_SINGLE_FACT_MUTATION);
    g_assert_cmpstr (audit.request_id, ==, "request-1");
    g_assert_cmpstr (audit.account_identity, ==, "account-1");
    g_assert_cmpstr (audit.scope_id, ==, "account-1");
    g_assert_cmpstr (audit.predicate_id, ==, "project_keyword");
    g_assert_cmpuint (audit.final_journal_sequence, ==, 1);

    remove_tree (root);
    remove_catalog_path (catalog_path);
}

/*
 * A fact-mutation service wired like wyreboxd should be: its derived-view
 * materialization mints identities with a minter, under a delivery
 * materialization's lock.
 */
typedef struct
{
    char *base;
    char *root;
    char *object_root;
    char *catalog_path;
    gint guid_counter;
    WyreboxJournalWriter *writer;
    WyreboxLocalObjectStore *object_store;
    WyreboxDaemonDeliveryMaterialization *materialization;
    WyreboxMailboxIdentityMinter *minter;
    WyreboxDaemonFactMutationService *service;
} ViewIdentityRig;

static void
view_identity_rig_open (ViewIdentityRig *rig)
{
    g_autoptr (GError) error = NULL;

    rig->writer = wyrebox_journal_writer_new (rig->root, &error);
    g_assert_no_error (error);
    rig->object_store = wyrebox_local_object_store_new (rig->object_root,
            &error);
    g_assert_no_error (error);
    rig->materialization = wyrebox_daemon_delivery_materialization_new (
        rig->catalog_path, rig->root, rig->writer, rig->object_store, &error);
    g_assert_no_error (error);
    rig->minter = wyrebox_mailbox_identity_minter_new (rig->root, rig->writer,
            generate_view_guid, &rig->guid_counter, NULL, &error);
    g_assert_no_error (error);
    rig->service = wyrebox_daemon_fact_mutation_service_new (rig->writer);
    wyrebox_daemon_fact_mutation_service_set_view_identity (rig->service,
        rig->materialization, wyrebox_daemon_mailbox_identity_mint_derived_view,
        g_object_ref (rig->minter), g_object_unref);
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_configure_wirelog_derived_view
            (rig->service, rig->root, rig->catalog_path, &error));
    g_assert_no_error (error);
}

static void
view_identity_rig_close (ViewIdentityRig *rig)
{
    g_clear_object (&rig->service);
    g_clear_object (&rig->minter);
    if (rig->materialization != NULL)
        wyrebox_daemon_delivery_materialization_stop (rig->materialization);
    g_clear_object (&rig->materialization);
    g_clear_object (&rig->object_store);
    g_clear_object (&rig->writer);
}

static void
view_identity_rig_set_up (ViewIdentityRig *rig)
{
    g_autoptr (GError) error = NULL;

    rig->base = g_dir_make_tmp ("wyrebox-fact-mutation-identity-XXXXXX",
            &error);
    g_assert_no_error (error);
    rig->root = g_build_filename (rig->base, "journal", NULL);
    rig->object_root = g_build_filename (rig->base, "objects", NULL);
    rig->catalog_path = create_catalog_path ();
    seed_materialization_catalog (rig->catalog_path, "account-1");
    view_identity_rig_open (rig);
}

static void
view_identity_rig_tear_down (ViewIdentityRig *rig)
{
    view_identity_rig_close (rig);
    remove_tree (rig->base);
    remove_catalog_path (rig->catalog_path);
    g_clear_pointer (&rig->catalog_path, g_free);
    g_clear_pointer (&rig->object_root, g_free);
    g_clear_pointer (&rig->root, g_free);
    g_clear_pointer (&rig->base, g_free);
}

static void
handle_project_keyword (WyreboxDaemonFactMutationService *service,
    const char *request_id, WyreboxDaemonFactMutationKind kind,
    const char *message_id)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonRequestIdentity) identity = { 0 };
    g_auto (WyreboxDaemonFactMutationRequest) mutation = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };

    g_assert_true (wyrebox_daemon_request_identity_init (&identity,
        request_id, "trusted-tool", "account-1", "fact-importer",
        "correlation-1", &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&mutation,
        kind, "project_keyword", "account-1",
        (const char *[]) { message_id, "view-projects", NULL }, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_fact_mutation_service_handle_identity (
            service, &identity, &mutation, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_SUCCESS);
}

/*
 * Returns the Projects view's identity row as "guid@offset:sequence", or
 * NULL when it has none.
 */
static char *
projects_identity_row (const char *catalog_path)
{
    TestDuckdbFixture fixture = { 0 };
    g_auto (duckdb_result) result = { 0 };
    char *guid = NULL;
    char *row = NULL;

    open_duckdb_fixture (catalog_path, &fixture);
    g_assert_cmpint (duckdb_query (fixture.connection,
        "SELECT mailbox_guid, journal_offset, journal_sequence "
        "FROM mailbox_identities WHERE account_id = 'account-1' "
        "AND namespace_kind = 'derived_view' "
        "AND namespace_id = 'view-projects';", &result), ==, DuckDBSuccess);
    if (duckdb_row_count (&result) == 1) {
        guid = duckdb_value_varchar (&result, 0, 0);
        row = g_strdup_printf ("%s@%" G_GUINT64_FORMAT ":%" G_GUINT64_FORMAT,
                guid, (guint64)duckdb_value_uint64 (&result, 1, 0),
                (guint64)duckdb_value_uint64 (&result, 2, 0));
        duckdb_free (guid);
    } else {
        g_assert_cmpuint (duckdb_row_count (&result), ==, 0);
    }
    close_duckdb_fixture (&fixture);

    return row;
}

/*
 * Returns every MailboxIdentityAssigned record as
 * "account:namespace_id=guid@offset:sequence", space-separated.
 */
static char *
identity_records (const char *root)
{
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalReader) reader = NULL;
    g_autoptr (GString) records = g_string_new (NULL);
    gboolean eof = FALSE;

    reader = wyrebox_journal_reader_new (root, &error);
    g_assert_no_error (error);
    for (;;) {
        g_auto (WyreboxJournalRecord) record = { 0 };
        g_auto (WyreboxMailboxIdentityAssignedPayload) payload = { 0 };

        if (!wyrebox_journal_reader_read_next (reader, &record, &eof, &error)) {
            g_assert_no_error (error);
            g_assert_true (eof);
            break;
        }
        if (record.event_type !=
            WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED)
            continue;

        g_assert_true (wyrebox_mailbox_identity_assigned_payload_decode (
                record.payload, &payload, &error));
        g_assert_no_error (error);
        g_string_append_printf (records, "%s%s:%s=%s@%" G_GUINT64_FORMAT
            ":%" G_GUINT64_FORMAT, records->len > 0 ? " " : "",
            payload.account_id, payload.namespace_id, payload.mailbox_guid,
            record.offset, record.sequence);
    }

    return g_string_free (g_steal_pointer (&records), FALSE);
}

static char *
select_projects_guid (const char *catalog_path)
{
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) catalog = NULL;
    g_auto (WyreboxDaemonMailboxSelectRequest) request = { 0 };
    g_auto (WyreboxDaemonMailboxSelectResult) result = { 0 };

    catalog = wyrebox_daemon_mailbox_catalog_duckdb_new (catalog_path, &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_mailbox_select_request_init (&request,
        "account-1", NULL, "Projects", &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_mailbox_catalog_duckdb_select (NULL, &request,
        &result, catalog, &error));
    g_assert_no_error (error);

    return g_strdup (result.mailbox_guid);
}

static void
test_fact_mutation_service_mints_identity_for_new_view (void)
{
    const WyreboxJournalEventType expected[] = {
        WYREBOX_JOURNAL_EVENT_FACT_INSERTED,
        WYREBOX_JOURNAL_EVENT_DAEMON_AUDIT_RECORDED,
        WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED,
        WYREBOX_JOURNAL_EVENT_DERIVED_VIEW_MEMBERSHIP_CHANGED,
    };
    ViewIdentityRig rig = { 0 };
    g_autofree char *records = NULL;
    g_autofree char *row = NULL;
    g_autofree char *expected_row = NULL;
    g_autofree char *guid = NULL;

    view_identity_rig_set_up (&rig);
    handle_project_keyword (rig.service, "request-1",
        WYREBOX_DAEMON_FACT_MUTATION_INSERT, "mail-1");

    assert_journal_events (rig.root, expected, G_N_ELEMENTS (expected), NULL);
    g_assert_cmpint (rig.guid_counter, ==, 1);

    /* The row is the one replay of the identity record would write. */
    records = identity_records (rig.root);
    row = projects_identity_row (rig.catalog_path);
    g_assert_nonnull (row);
    expected_row = g_strdup_printf ("account-1:view-projects=%s", row);
    g_assert_cmpstr (records, ==, expected_row);
    g_assert_true (g_str_has_prefix (row, VIEW_GUID (1) "@"));
    g_assert_true (g_str_has_suffix (row, ":3"));

    /* SELECT works without seeding an identity. */
    guid = select_projects_guid (rig.catalog_path);
    g_assert_cmpstr (guid, ==, VIEW_GUID (1));
    g_assert_cmpuint (query_catalog_uint64 (rig.catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships "
        "WHERE account_id = 'account-1' AND view_id = 'view-projects' "
        "AND is_visible = TRUE;"), ==, 1);

    view_identity_rig_tear_down (&rig);
}

static void
test_fact_mutation_service_second_mutation_keeps_view_identity (void)
{
    ViewIdentityRig rig = { 0 };
    g_autofree char *first = NULL;
    g_autofree char *second = NULL;
    g_autofree char *records = NULL;

    view_identity_rig_set_up (&rig);
    handle_project_keyword (rig.service, "request-1",
        WYREBOX_DAEMON_FACT_MUTATION_INSERT, "mail-1");
    first = projects_identity_row (rig.catalog_path);
    records = identity_records (rig.root);

    handle_project_keyword (rig.service, "request-2",
        WYREBOX_DAEMON_FACT_MUTATION_INSERT, "mail-2");
    second = projects_identity_row (rig.catalog_path);

    g_assert_cmpstr (second, ==, first);
    g_assert_cmpint (rig.guid_counter, ==, 1);
    g_assert_cmpuint (count_journal_event_type (rig.root,
        WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED), ==, 1);
    g_assert_cmpuint (query_catalog_uint64 (rig.catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships "
        "WHERE account_id = 'account-1' AND view_id = 'view-projects' "
        "AND is_visible = TRUE;"), ==, 2);

    view_identity_rig_tear_down (&rig);
}

static void
test_fact_mutation_service_view_identity_survives_catalog_rebuild (void)
{
    ViewIdentityRig rig = { 0 };
    g_autoptr (GError) error = NULL;
    g_autofree char *records = NULL;
    g_autofree char *rebuilt_records = NULL;
    g_autofree char *row = NULL;
    g_autofree char *rebuilt_row = NULL;
    g_autofree char *guid = NULL;

    view_identity_rig_set_up (&rig);
    handle_project_keyword (rig.service, "request-1",
        WYREBOX_DAEMON_FACT_MUTATION_INSERT, "mail-1");
    records = identity_records (rig.root);
    row = projects_identity_row (rig.catalog_path);
    g_assert_nonnull (row);

    /* Rebuild: a fresh catalog and a restarted daemon on the same journal. */
    view_identity_rig_close (&rig);
    remove_catalog_path (rig.catalog_path);
    g_clear_pointer (&rig.catalog_path, g_free);
    rig.catalog_path = create_catalog_path ();
    seed_materialization_catalog (rig.catalog_path, "account-1");
    view_identity_rig_open (&rig);
    g_assert_null (projects_identity_row (rig.catalog_path));

    /*
     * The fact path rewrites the view first: the minter, rebuilt from the
     * journal, supplies the original record, so the row is written at its
     * journal position and nothing is minted.
     */
    g_assert_true
        (wyrebox_daemon_fact_mutation_service_catch_up_wirelog_derived_view
            (rig.service, "account-1", &error));
    g_assert_no_error (error);

    rebuilt_records = identity_records (rig.root);
    rebuilt_row = projects_identity_row (rig.catalog_path);
    g_assert_cmpstr (rebuilt_records, ==, records);
    g_assert_cmpstr (rebuilt_row, ==, row);
    g_assert_cmpint (rig.guid_counter, ==, 1);
    guid = select_projects_guid (rig.catalog_path);
    g_assert_cmpstr (guid, ==, VIEW_GUID (1));

    /* Replaying the identity record afterwards changes nothing. */
    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            rig.materialization, &error));
    g_assert_no_error (error);
    g_clear_pointer (&rebuilt_row, g_free);
    rebuilt_row = projects_identity_row (rig.catalog_path);
    g_assert_cmpstr (rebuilt_row, ==, row);

    view_identity_rig_tear_down (&rig);
}

typedef struct
{
    WyreboxDaemonDeliveryMaterialization *materialization;
    WyreboxMailboxIdentityMinter *minter;
    GThread *contender;
    GMutex mutex;
    GCond cond;
    gboolean contender_started;
    gint contender_done;
    gboolean done_while_minting;
} LockProbe;

static gpointer
probe_contend_for_lock (gpointer user_data)
{
    LockProbe *probe = user_data;
    g_autoptr (GPtrArray) mailboxes = NULL;
    g_autoptr (GError) error = NULL;

    g_mutex_lock (&probe->mutex);
    probe->contender_started = TRUE;
    g_cond_signal (&probe->cond);
    g_mutex_unlock (&probe->mutex);

    g_assert_true (wyrebox_daemon_delivery_materialization_list_mailboxes (
            probe->materialization, &mailboxes, &error));
    g_assert_no_error (error);
    g_atomic_int_set (&probe->contender_done, 1);

    return NULL;
}

/*
 * Mints like wyreboxd, after checking that a locked materialization
 * operation started on another thread cannot finish meanwhile.
 */
static gboolean
probe_view_identity (const gchar *account_id, const gchar *view_id,
    gpointer user_data, gchar **out_guid, guint64 *out_journal_offset,
    guint64 *out_journal_sequence, GError **error)
{
    LockProbe *probe = user_data;

    probe->contender = g_thread_new ("contender", probe_contend_for_lock,
            probe);
    g_mutex_lock (&probe->mutex);
    while (!probe->contender_started)
        g_cond_wait (&probe->cond, &probe->mutex);
    g_mutex_unlock (&probe->mutex);

    /* Best effort: a held lock means this can never fail a correct build. */
    g_usleep (50 * G_TIME_SPAN_MILLISECOND);
    probe->done_while_minting = g_atomic_int_get (&probe->contender_done) != 0;

    return wyrebox_daemon_mailbox_identity_mint_derived_view (account_id,
               view_id, probe->minter, out_guid, out_journal_offset,
               out_journal_sequence, error);
}

static void
test_fact_mutation_service_mints_under_materialization_lock (void)
{
    ViewIdentityRig rig = { 0 };
    LockProbe probe = { 0 };
    g_autofree char *guid = NULL;

    view_identity_rig_set_up (&rig);
    probe.materialization = rig.materialization;
    probe.minter = rig.minter;
    g_mutex_init (&probe.mutex);
    g_cond_init (&probe.cond);
    wyrebox_daemon_fact_mutation_service_set_view_identity (rig.service,
        rig.materialization, probe_view_identity, &probe, NULL);

    handle_project_keyword (rig.service, "request-1",
        WYREBOX_DAEMON_FACT_MUTATION_INSERT, "mail-1");

    g_assert_nonnull (probe.contender);
    g_thread_join (g_steal_pointer (&probe.contender));
    g_assert_false (probe.done_while_minting);
    g_assert_cmpint (g_atomic_int_get (&probe.contender_done), ==, 1);
    guid = select_projects_guid (rig.catalog_path);
    g_assert_cmpstr (guid, ==, VIEW_GUID (1));

    view_identity_rig_tear_down (&rig);
    g_cond_clear (&probe.cond);
    g_mutex_clear (&probe.mutex);
}

static gboolean
fail_view_identity (const gchar *account_id, const gchar *view_id,
    gpointer user_data, gchar **out_guid, guint64 *out_journal_offset,
    guint64 *out_journal_sequence, GError **error)
{
    (void)account_id;
    (void)view_id;
    (void)user_data;
    (void)out_guid;
    (void)out_journal_offset;
    (void)out_journal_sequence;
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_BUSY, "identity unavailable");
    return FALSE;
}

static void
test_fact_mutation_service_identity_failure_leaves_no_view_row (void)
{
    const WyreboxJournalEventType expected[] = {
        WYREBOX_JOURNAL_EVENT_FACT_INSERTED,
        WYREBOX_JOURNAL_EVENT_DAEMON_AUDIT_RECORDED,
    };
    ViewIdentityRig rig = { 0 };
    g_autoptr (GError) error = NULL;
    g_autofree char *row = NULL;

    view_identity_rig_set_up (&rig);
    wyrebox_daemon_fact_mutation_service_set_view_identity (rig.service,
        rig.materialization, fail_view_identity, NULL, NULL);

    /* The facts are durable, so the mutation still succeeds. */
    handle_project_keyword (rig.service, "request-1",
        WYREBOX_DAEMON_FACT_MUTATION_INSERT, "mail-1");
    assert_journal_events (rig.root, expected, G_N_ELEMENTS (expected), NULL);

    row = projects_identity_row (rig.catalog_path);
    g_assert_null (row);
    g_assert_cmpuint (query_catalog_uint64 (rig.catalog_path,
        "SELECT COUNT(*) FROM derived_views;"), ==, 0);
    g_assert_cmpuint (query_catalog_uint64 (rig.catalog_path,
        "SELECT COUNT(*) FROM derived_view_memberships;"), ==, 0);

    /* The lock was released: the next pass still runs. */
    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            rig.materialization, &error));
    g_assert_no_error (error);

    view_identity_rig_tear_down (&rig);
}

int
main (int argc, char **argv)
{
    g_test_init (&argc, &argv, NULL);

    g_test_add_func ("/daemon-api/fact-mutation-service/handles-request",
        test_fact_mutation_service_handles_request);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "rejects-identity-without-caller",
        test_fact_mutation_service_rejects_identity_without_caller);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "rejects-unauthorized-identity",
        test_fact_mutation_service_rejects_unauthorized_identity);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "rejects-legacy-skill-identity",
        test_fact_mutation_service_rejects_legacy_skill_identity);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "rejects-admin-cli-identity",
        test_fact_mutation_service_rejects_admin_cli_identity);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "rejects-identity-without-account-scope",
        test_fact_mutation_service_rejects_identity_without_account_scope);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "rejects-mismatched-account-scope",
        test_fact_mutation_service_rejects_mismatched_account_scope);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "rejects-null-identity-request",
        test_fact_mutation_service_rejects_null_identity_request);
    g_test_add_func ("/daemon-api/fact-mutation-service/runs-commit-hook",
        test_fact_mutation_service_runs_commit_hook);
    g_test_add_func ("/daemon-api/fact-mutation-service/handles-identity",
        test_fact_mutation_service_handles_identity);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "catches-up-configured-wirelog-view",
        test_fact_mutation_service_catches_up_configured_wirelog_view);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "materializes-registered-wirelog-views",
        test_fact_mutation_service_materializes_registered_wirelog_views);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "skips-disabled-wirelog-views",
        test_fact_mutation_service_skips_disabled_wirelog_views);
    g_test_add_func ("/daemon-api/fact-mutation-service/catch-up-is-idempotent",
        test_fact_mutation_service_catch_up_is_idempotent);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "catch-up-applies-retract-history",
        test_fact_mutation_service_catch_up_applies_retract_history);
    g_test_add_func
        ("/daemon-api/fact-mutation-service/catch-up-is-account-scoped",
        test_fact_mutation_service_catch_up_is_account_scoped);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "catch-up-requires-configuration",
        test_fact_mutation_service_catch_up_requires_configuration);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "catch-up-requires-scope-id",
        test_fact_mutation_service_catch_up_requires_scope_id);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "derived-view-catalog-rejects-invalid-definition",
        test_derived_view_catalog_rejects_invalid_definition);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "materializes-configured-wirelog-view",
        test_fact_mutation_service_materializes_configured_wirelog_view);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "retracts-materialized-configured-wirelog-view",
        test_fact_mutation_service_retracts_materialized_configured_wirelog_view);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "keeps-success-when-materialization-fails",
        test_fact_mutation_service_keeps_success_when_materialization_fails);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "mints-identity-for-new-view",
        test_fact_mutation_service_mints_identity_for_new_view);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "second-mutation-keeps-view-identity",
        test_fact_mutation_service_second_mutation_keeps_view_identity);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "view-identity-survives-catalog-rebuild",
        test_fact_mutation_service_view_identity_survives_catalog_rebuild);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "mints-under-materialization-lock",
        test_fact_mutation_service_mints_under_materialization_lock);
    g_test_add_func ("/daemon-api/fact-mutation-service/"
        "identity-failure-leaves-no-view-row",
        test_fact_mutation_service_identity_failure_leaves_no_view_row);

    return g_test_run ();
}
