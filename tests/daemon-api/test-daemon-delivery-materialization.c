#include "wyrebox-daemon-delivery-materialization.h"
#include "wyrebox-daemon-mailbox-catalog-duckdb.h"
#include "wyrebox-daemon-runtime.h"
#include "wyrebox-delivery-materializer.h"
#include "wyrebox-duckdb-shared.h"
#include "wyrebox-eml-ingestor.h"
#include "wyrebox-facts-extracted-payload.h"
#include "wyrebox-journal-writer.h"
#include "wyrebox-local-object-store.h"
#include "wyrebox-schema-metadata-store.h"

#include <duckdb.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <unistd.h>

#define JOURNAL_SEGMENT_NAME "00000000000000000000.wbj"

typedef struct
{
    gchar *root;
    gchar *object_root;
    gchar *journal_root;
    gchar *catalog_path;
    WyreboxLocalObjectStore *object_store;
    WyreboxJournalWriter *writer;
    WyreboxEmlIngestor *ingestor;
} Fixture;

static void
remove_tree (const char *path)
{
    g_autoptr (GDir) dir = NULL;
    const char *name = NULL;

    dir = g_dir_open (path, 0, NULL);
    if (dir == NULL) {
        (void)g_remove (path);
        return;
    }

    while ((name = g_dir_read_name (dir)) != NULL) {
        g_autofree char *child = g_build_filename (path, name, NULL);

        remove_tree (child);
    }

    (void)g_rmdir (path);
}

static gchar *
prepare_catalog (const Fixture *fixture, const gchar *name)
{
    g_autoptr (GError) error = NULL;
    gchar *path = g_build_filename (fixture->root, name, NULL);

    g_assert_true (wyrebox_daemon_runtime_prepare_catalog (
            fixture->journal_root, path, FALSE, &error));
    g_assert_no_error (error);

    return path;
}

static void
fixture_set_up (Fixture *fixture)
{
    g_autoptr (GError) error = NULL;

    fixture->root = g_dir_make_tmp ("wyrebox-daemon-materialization-XXXXXX",
            &error);
    g_assert_no_error (error);
    fixture->object_root = g_build_filename (fixture->root, "objects", NULL);
    fixture->journal_root = g_build_filename (fixture->root, "journal", NULL);

    fixture->object_store =
        wyrebox_local_object_store_new (fixture->object_root, &error);
    g_assert_no_error (error);
    fixture->writer = wyrebox_journal_writer_new (fixture->journal_root,
            &error);
    g_assert_no_error (error);
    fixture->ingestor = wyrebox_eml_ingestor_new_with_journal (
        fixture->object_store, fixture->writer);
    fixture->catalog_path = prepare_catalog (fixture, "catalog.duckdb");
}

static void
fixture_tear_down (Fixture *fixture)
{
    g_clear_object (&fixture->ingestor);
    g_clear_object (&fixture->writer);
    g_clear_object (&fixture->object_store);
    remove_tree (fixture->root);
    g_clear_pointer (&fixture->catalog_path, g_free);
    g_clear_pointer (&fixture->journal_root, g_free);
    g_clear_pointer (&fixture->object_root, g_free);
    g_clear_pointer (&fixture->root, g_free);
}

static WyreboxDaemonDeliveryMaterialization *
new_materialization (const Fixture *fixture, const gchar *catalog_path)
{
    g_autoptr (GError) error = NULL;
    WyreboxDaemonDeliveryMaterialization *materialization = NULL;

    materialization = wyrebox_daemon_delivery_materialization_new (
        catalog_path, fixture->journal_root, fixture->writer,
        fixture->object_store, &error);
    g_assert_no_error (error);
    g_assert_nonnull (materialization);

    return materialization;
}

static void
ingest (Fixture *fixture, const gchar *fixture_name, const gchar *delivery_id,
    const gchar *account_id, WyreboxEmlIngestResult *out_result)
{
    const char *fixture_dir = g_getenv ("WYREBOX_EML_FIXTURE_DIR");
    const gchar *const recipients[] = { "user@example.test", NULL };
    g_autofree gchar *path = NULL;
    g_autofree gchar *contents = NULL;
    g_autoptr (GBytes) input = NULL;
    g_autoptr (GError) error = NULL;
    gsize length = 0;

    g_assert_nonnull (fixture_dir);
    path = g_build_filename (fixture_dir, fixture_name, NULL);
    g_assert_true (g_file_get_contents (path, &contents, &length, &error));
    g_assert_no_error (error);
    input = g_bytes_new_take (g_steal_pointer (&contents), length);

    if (account_id == NULL) {
        g_assert_true (wyrebox_eml_ingestor_ingest_bytes (fixture->ingestor,
            input, out_result, &error));
    } else {
        g_assert_true (wyrebox_eml_ingestor_ingest_delivery_bytes (
                fixture->ingestor, input, delivery_id, NULL, account_id,
                "sender@example.test", recipients, out_result, &error));
    }
    g_assert_no_error (error);
}

static void
exec_catalog_sql (const gchar *catalog_path, const gchar *sql)
{
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;
    duckdb_result result;
    g_autoptr (GError) error = NULL;

    g_assert_true (wyrebox_duckdb_open_shared (catalog_path, &database,
        &error));
    g_assert_no_error (error);
    g_assert_cmpint (duckdb_connect (database, &connection), ==,
        DuckDBSuccess);
    if (duckdb_query (connection, sql, &result) != DuckDBSuccess)
        g_error ("query failed: %s: %s", sql, duckdb_result_error (&result));
    duckdb_destroy_result (&result);
    duckdb_disconnect (&connection);
    duckdb_close (&database);
}

static guint64
query_catalog_uint64 (const gchar *catalog_path, const gchar *sql)
{
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;
    duckdb_result result;
    g_autoptr (GError) error = NULL;
    guint64 value = 0;

    g_assert_true (wyrebox_duckdb_open_shared (catalog_path, &database,
        &error));
    g_assert_no_error (error);
    g_assert_cmpint (duckdb_connect (database, &connection), ==,
        DuckDBSuccess);
    if (duckdb_query (connection, sql, &result) != DuckDBSuccess)
        g_error ("query failed: %s: %s", sql, duckdb_result_error (&result));
    g_assert_cmpuint (duckdb_row_count (&result), ==, 1);
    value = duckdb_value_uint64 (&result, 0, 0);
    duckdb_destroy_result (&result);
    duckdb_disconnect (&connection);
    duckdb_close (&database);

    return value;
}

static guint64
inbox_uid (const gchar *catalog_path, const gchar *account_id,
    const WyreboxEmlIngestResult *result)
{
    g_autofree gchar *sql = g_strdup_printf ("SELECT m.uid FROM "
            "mailbox_memberships m JOIN mailboxes b "
            "ON b.mailbox_id = m.mailbox_id WHERE b.account_id = '%s' "
            "AND b.imap_name = 'INBOX' AND m.journal_offset = %"
            G_GUINT64_FORMAT " AND m.journal_sequence = %" G_GUINT64_FORMAT ";",
            account_id, result->journal_offset, result->journal_sequence);

    return query_catalog_uint64 (catalog_path, sql);
}

static void
assert_checkpoint (const gchar *catalog_path,
    const WyreboxEmlIngestResult *result)
{
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT journal_offset FROM materialization_checkpoint "
        "WHERE checkpoint_key = 'materialization';"), ==,
        result->journal_offset);
    g_assert_cmpuint (query_catalog_uint64 (catalog_path,
        "SELECT journal_sequence FROM materialization_checkpoint "
        "WHERE checkpoint_key = 'materialization';"), ==,
        result->journal_sequence);
}

static void
seed_unselectable_account_b_inbox (const Fixture *fixture)
{
    exec_catalog_sql (fixture->catalog_path,
        "INSERT INTO accounts (account_id) VALUES ('account-b');");
    exec_catalog_sql (fixture->catalog_path,
        "INSERT INTO mailboxes ("
        "mailbox_id, account_id, imap_name, is_selectable, is_visible"
        ") VALUES ('inbox-b', 'account-b', 'INBOX', FALSE, TRUE);");
}

static void
make_account_b_inbox_selectable (const Fixture *fixture)
{
    exec_catalog_sql (fixture->catalog_path,
        "UPDATE mailboxes SET is_selectable = TRUE "
        "WHERE mailbox_id = 'inbox-b';");
}

static guint64
account_membership_count (const gchar *catalog_path, const gchar *account_id)
{
    g_autofree gchar *sql = g_strdup_printf ("SELECT COUNT(*) FROM "
            "mailbox_memberships WHERE account_id = '%s';", account_id);

    return query_catalog_uint64 (catalog_path, sql);
}

static void
assert_status (WyreboxDaemonDeliveryMaterialization *materialization,
    WyreboxDaemonDeliveryMaterializationState state,
    guint consecutive_failures, guint next_retry_interval_ms,
    const gchar *held_account)
{
    g_auto (WyreboxDaemonDeliveryMaterializationStatus) status = { 0 };

    wyrebox_daemon_delivery_materialization_get_status (materialization,
        &status);
    g_assert_cmpint (status.state, ==, state);
    g_assert_cmpuint (status.consecutive_failures, ==, consecutive_failures);
    g_assert_cmpuint (status.next_retry_interval_ms, ==,
        next_retry_interval_ms);
    g_assert_nonnull (status.held_accounts);
    if (held_account == NULL) {
        g_assert_cmpuint (g_strv_length (status.held_accounts), ==, 0);
    } else {
        g_assert_cmpuint (g_strv_length (status.held_accounts), ==, 1);
        g_assert_cmpstr (status.held_accounts[0], ==, held_account);
    }
    if (state == WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_OK)
        g_assert_null (status.last_error);
    else
        g_assert_nonnull (status.last_error);
}

static void
wait_for_consecutive_failures (WyreboxDaemonDeliveryMaterialization
    *materialization, guint expected)
{
    gint64 deadline = g_get_monotonic_time () + 10 * G_TIME_SPAN_SECOND;

    for (;;) {
        g_auto (WyreboxDaemonDeliveryMaterializationStatus) status = { 0 };

        wyrebox_daemon_delivery_materialization_get_status (materialization,
            &status);
        if (status.consecutive_failures >= expected) {
            g_assert_cmpuint (status.consecutive_failures, ==, expected);
            return;
        }
        g_assert_cmpint (g_get_monotonic_time (), <, deadline);
        g_main_context_iteration (NULL, TRUE);
    }
}

static gint64
fake_clock (gpointer user_data)
{
    return *(const gint64 *)user_data;
}

/*
 * Short retries with a frozen warning clock, so a slow run cannot open a new
 * rate-limit window and emit an unexpected, fatal warning.
 */
static void
use_fast_retries (WyreboxDaemonDeliveryMaterialization *materialization,
    gint64 *now)
{
    wyrebox_daemon_delivery_materialization_set_retry_backoff (
        materialization, 10, 40);
    wyrebox_daemon_delivery_materialization_set_clock (materialization,
        fake_clock, now);
}

static void
test_catch_up_materializes_into_account_inbox (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) catalog = NULL;
    g_auto (WyreboxDaemonMailboxSelectRequest) request = { 0 };
    g_auto (WyreboxDaemonMailboxSelectResult) result = { 0 };
    g_auto (WyreboxEmlIngestResult) first = { 0 };
    g_auto (WyreboxEmlIngestResult) second = { 0 };
    g_autoptr (GError) error = NULL;

    catalog = wyrebox_daemon_mailbox_catalog_duckdb_new (
        fixture->catalog_path, &error);
    g_assert_no_error (error);
    materialization = new_materialization (fixture, fixture->catalog_path);

    ingest (fixture, "simple-crlf.eml", "delivery-1", "account-1", &first);
    ingest (fixture, "duplicate-message-id.eml", "delivery-2", "account-1",
        &second);
    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            materialization, &error));
    g_assert_no_error (error);

    /* wyreboxd mints INBOX's identity before delivery; this test ingests
     * without it, so SELECT is a temporary failure until the row exists. */
    g_assert_true (wyrebox_daemon_mailbox_select_request_init (&request,
        "account-1", NULL, "INBOX", &error));
    g_assert_no_error (error);
    g_assert_false (wyrebox_daemon_mailbox_catalog_duckdb_select (NULL,
        &request, &result, catalog, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_BUSY);
    g_clear_error (&error);
    exec_catalog_sql (fixture->catalog_path,
        "INSERT INTO mailbox_identities (account_id, namespace_kind, "
        "namespace_id, mailbox_guid, journal_offset, journal_sequence) "
        "SELECT account_id, 'mailbox', mailbox_id, "
        "'01890a5d-ac96-7000-8000-000000000001', 1, 1 FROM mailboxes "
        "WHERE account_id = 'account-1' AND imap_name = 'INBOX';");

    g_assert_true (wyrebox_daemon_mailbox_catalog_duckdb_select (NULL,
        &request, &result, catalog, &error));
    g_assert_no_error (error);
    g_assert_cmpstr (result.mailbox_guid, ==,
        "01890a5d-ac96-7000-8000-000000000001");
    g_assert_cmpuint (result.message_count, ==, 2);
    g_assert_cmpuint (result.uid_next, ==, 3);
    g_assert_cmpuint (inbox_uid (fixture->catalog_path, "account-1", &second),
        ==, 2);
}

static void
test_catch_up_ignores_bytes_past_durable_end (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_auto (WyreboxEmlIngestResult) first = { 0 };
    g_autoptr (GError) error = NULL;
    g_autofree gchar *segment_path = NULL;
    int fd = -1;

    materialization = new_materialization (fixture, fixture->catalog_path);
    ingest (fixture, "simple-crlf.eml", "delivery-1", "account-1", &first);

    segment_path = g_build_filename (fixture->journal_root,
            JOURNAL_SEGMENT_NAME, NULL);
    fd = open (segment_path, O_WRONLY | O_APPEND | O_CLOEXEC);
    g_assert_cmpint (fd, >=, 0);
    g_assert_cmpint (write (fd, "WYREJNL1", 8), ==, 8);
    g_assert_cmpint (close (fd), ==, 0);

    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            materialization, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (inbox_uid (fixture->catalog_path, "account-1", &first),
        ==, 1);
    assert_checkpoint (fixture->catalog_path, &first);
}

static void
test_retry_resumes_after_failed_run (Fixture *fixture, gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_autoptr (WyreboxDaemonDeliveryMaterialization) rebuild = NULL;
    g_autofree gchar *rebuilt_path = NULL;
    g_auto (WyreboxEmlIngestResult) first = { 0 };
    g_auto (WyreboxEmlIngestResult) second = { 0 };
    g_auto (WyreboxEmlIngestResult) third = { 0 };
    g_autoptr (GError) error = NULL;
    gint64 deadline = 0;
    gint64 now = 0;

    seed_unselectable_account_b_inbox (fixture);

    materialization = new_materialization (fixture, fixture->catalog_path);
    use_fast_retries (materialization, &now);
    ingest (fixture, "simple-crlf.eml", "delivery-1", "account-a", &first);
    ingest (fixture, "duplicate-message-id.eml", "delivery-2", "account-b",
        &second);
    ingest (fixture, "simple-crlf.eml", "delivery-3", "account-a", &third);

    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "*delivery materialization held account account-b*journal offset*"
        "sequence*inbox-b*retry in 10 ms*");
    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry (
        materialization);
    g_test_assert_expected_messages ();
    g_assert_true (wyrebox_daemon_delivery_materialization_is_retry_pending (
            materialization));
    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_HELD, 1, 10, "account-b");
    g_assert_cmpuint (inbox_uid (fixture->catalog_path, "account-a", &first),
        ==, 1);
    g_assert_cmpuint (inbox_uid (fixture->catalog_path, "account-a", &third),
        ==, 2);
    g_assert_cmpuint (account_membership_count (fixture->catalog_path,
        "account-b"), ==, 0);
    assert_checkpoint (fixture->catalog_path, &first);

    make_account_b_inbox_selectable (fixture);

    deadline = g_get_monotonic_time () + 10 * G_TIME_SPAN_SECOND;
    while (wyrebox_daemon_delivery_materialization_is_retry_pending (
            materialization)) {
        g_assert_cmpint (g_get_monotonic_time (), <, deadline);
        g_main_context_iteration (NULL, TRUE);
    }

    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_OK, 0, 10, NULL);
    g_assert_cmpuint (inbox_uid (fixture->catalog_path, "account-b", &second),
        ==, 1);
    g_assert_cmpuint (inbox_uid (fixture->catalog_path, "account-a", &third),
        ==, 2);
    assert_checkpoint (fixture->catalog_path, &third);

    rebuilt_path = prepare_catalog (fixture, "rebuilt.duckdb");
    rebuild = new_materialization (fixture, rebuilt_path);
    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (rebuild,
        &error));
    g_assert_no_error (error);
    g_assert_cmpuint (inbox_uid (rebuilt_path, "account-a", &first), ==, 1);
    g_assert_cmpuint (inbox_uid (rebuilt_path, "account-b", &second), ==, 1);
    g_assert_cmpuint (inbox_uid (rebuilt_path, "account-a", &third), ==, 2);
}

static void
test_records_before_checkpoint_need_no_account (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_auto (WyreboxSchemaMigrationMetadataState) metadata = { 0 };
    g_auto (WyreboxEmlIngestResult) legacy = { 0 };
    g_auto (WyreboxEmlIngestResult) delivered = { 0 };
    g_autoptr (GError) error = NULL;

    ingest (fixture, "simple-crlf.eml", NULL, NULL, &legacy);

    store = wyrebox_schema_metadata_store_new_duckdb (fixture->catalog_path,
            &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_load (store, &metadata,
        &error));
    g_assert_no_error (error);
    metadata.materialization_checkpoint_present = TRUE;
    metadata.materialization_checkpoint_journal_offset = legacy.journal_offset;
    metadata.materialization_checkpoint_sequence = legacy.journal_sequence;
    g_assert_true (wyrebox_schema_metadata_store_save (store, &metadata,
        &error));
    g_assert_no_error (error);
    g_clear_object (&store);

    ingest (fixture, "duplicate-message-id.eml", "delivery-2", "account-1",
        &delivered);
    materialization = new_materialization (fixture, fixture->catalog_path);
    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            materialization, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (inbox_uid (fixture->catalog_path, "account-1",
        &delivered), ==, 1);
}

static void
test_pending_record_without_account_fails (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_auto (WyreboxEmlIngestResult) legacy = { 0 };
    g_autoptr (GError) error = NULL;

    ingest (fixture, "simple-crlf.eml", NULL, NULL, &legacy);
    materialization = new_materialization (fixture, fixture->catalog_path);

    g_assert_false (wyrebox_daemon_delivery_materialization_catch_up (
            materialization, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_assert_false (wyrebox_daemon_delivery_materialization_is_retry_pending (
            materialization));
}

static void
test_stop_cancels_retry_and_releases_reference (Fixture *fixture,
    gconstpointer user_data)
{
    WyreboxDaemonDeliveryMaterialization *materialization = NULL;
    g_auto (WyreboxEmlIngestResult) delivered = { 0 };

    seed_unselectable_account_b_inbox (fixture);
    ingest (fixture, "simple-crlf.eml", "delivery-1", "account-b", &delivered);

    materialization = new_materialization (fixture, fixture->catalog_path);
    g_object_add_weak_pointer (G_OBJECT (materialization),
        (gpointer *)&materialization);

    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "*delivery materialization held account account-b*inbox-b*"
        "retry in 5000 ms*");
    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry (
        materialization);
    g_test_assert_expected_messages ();
    g_assert_true (wyrebox_daemon_delivery_materialization_is_retry_pending (
            materialization));

    wyrebox_daemon_delivery_materialization_stop (materialization);
    g_assert_false (wyrebox_daemon_delivery_materialization_is_retry_pending (
            materialization));

    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "*delivery materialization held account account-b*inbox-b*"
        "service stopped, no retry scheduled*");
    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry (
        materialization);
    g_test_assert_expected_messages ();
    g_assert_false (wyrebox_daemon_delivery_materialization_is_retry_pending (
            materialization));

    g_object_unref (materialization);
    g_assert_null (materialization);
}

static void
test_catch_up_with_held_account_schedules_retry (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_auto (WyreboxEmlIngestResult) held = { 0 };
    g_auto (WyreboxEmlIngestResult) healthy = { 0 };
    g_autoptr (GError) error = NULL;

    seed_unselectable_account_b_inbox (fixture);
    ingest (fixture, "simple-crlf.eml", "delivery-1", "account-b", &held);
    ingest (fixture, "duplicate-message-id.eml", "delivery-2", "account-a",
        &healthy);
    materialization = new_materialization (fixture, fixture->catalog_path);

    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "*delivery materialization held account account-b*inbox-b*");
    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            materialization, &error));
    g_assert_no_error (error);
    g_test_assert_expected_messages ();

    g_assert_true (wyrebox_daemon_delivery_materialization_is_retry_pending (
            materialization));
    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_HELD, 1, 5000,
        "account-b");
    g_assert_cmpuint (inbox_uid (fixture->catalog_path, "account-a",
        &healthy), ==, 1);

    wyrebox_daemon_delivery_materialization_stop (materialization);
}

/*
 * Two INBOX rows whose names differ only in case, neither named exactly
 * INBOX, leave account-b without a single INBOX (#323): its deliveries are
 * held, naming both rows, while account-a still materializes.
 */
static void
test_inbox_case_variants_hold_account (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_auto (WyreboxEmlIngestResult) held = { 0 };
    g_auto (WyreboxEmlIngestResult) healthy = { 0 };
    g_autoptr (GError) error = NULL;

    exec_catalog_sql (fixture->catalog_path,
        "INSERT INTO accounts (account_id) VALUES ('account-b');");
    exec_catalog_sql (fixture->catalog_path,
        "INSERT INTO mailboxes ("
        "mailbox_id, account_id, imap_name, is_selectable, is_visible"
        ") VALUES ('inbox-b', 'account-b', 'inbox', TRUE, TRUE),"
        "('legacy-b', 'account-b', 'Inbox', TRUE, TRUE);");
    ingest (fixture, "simple-crlf.eml", "delivery-1", "account-b", &held);
    ingest (fixture, "duplicate-message-id.eml", "delivery-2", "account-a",
        &healthy);
    materialization = new_materialization (fixture, fixture->catalog_path);

    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "*delivery materialization held account account-b*"
        "differ only in case*inbox-b (inbox)*legacy-b (Inbox)*");
    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            materialization, &error));
    g_assert_no_error (error);
    g_test_assert_expected_messages ();

    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_HELD, 1, 5000,
        "account-b");
    g_assert_cmpuint (account_membership_count (fixture->catalog_path,
        "account-b"), ==, 0);
    g_assert_cmpuint (inbox_uid (fixture->catalog_path, "account-a",
        &healthy), ==, 1);

    wyrebox_daemon_delivery_materialization_stop (materialization);
}

static void
test_held_account_does_not_block_later_deliveries (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_auto (WyreboxEmlIngestResult) a1 = { 0 };
    g_auto (WyreboxEmlIngestResult) b1 = { 0 };
    g_auto (WyreboxEmlIngestResult) a2 = { 0 };
    g_auto (WyreboxEmlIngestResult) b2 = { 0 };

    seed_unselectable_account_b_inbox (fixture);
    materialization = new_materialization (fixture, fixture->catalog_path);

    ingest (fixture, "simple-crlf.eml", "delivery-a1", "account-a", &a1);
    ingest (fixture, "duplicate-message-id.eml", "delivery-b1", "account-b",
        &b1);
    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "*delivery materialization held account account-b*");
    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry (
        materialization);
    g_test_assert_expected_messages ();

    ingest (fixture, "simple-crlf.eml", "delivery-a2", "account-a", &a2);
    ingest (fixture, "duplicate-message-id.eml", "delivery-b2", "account-b",
        &b2);
    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry (
        materialization);

    g_assert_cmpuint (inbox_uid (fixture->catalog_path, "account-a", &a1), ==,
        1);
    g_assert_cmpuint (inbox_uid (fixture->catalog_path, "account-a", &a2), ==,
        2);
    g_assert_cmpuint (account_membership_count (fixture->catalog_path,
        "account-b"), ==, 0);
    assert_checkpoint (fixture->catalog_path, &a1);
    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_HELD, 1, 5000,
        "account-b");

    wyrebox_daemon_delivery_materialization_stop (materialization);
}

static void
test_retry_backoff_doubles_and_caps (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_auto (WyreboxEmlIngestResult) held = { 0 };
    gint64 now = 0;

    seed_unselectable_account_b_inbox (fixture);
    ingest (fixture, "simple-crlf.eml", "delivery-1", "account-b", &held);
    materialization = new_materialization (fixture, fixture->catalog_path);
    use_fast_retries (materialization, &now);

    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "*delivery materialization held account account-b*retry in 10 ms*");
    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry (
        materialization);
    g_test_assert_expected_messages ();
    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_HELD, 1, 10, "account-b");

    wait_for_consecutive_failures (materialization, 2);
    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_HELD, 2, 20, "account-b");
    wait_for_consecutive_failures (materialization, 3);
    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_HELD, 3, 40, "account-b");
    wait_for_consecutive_failures (materialization, 4);
    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_HELD, 4, 40, "account-b");

    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry (
        materialization);
    g_assert_true (wyrebox_daemon_delivery_materialization_is_retry_pending (
            materialization));
    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_HELD, 4, 40, "account-b");

    now = 40 * G_TIME_SPAN_MILLISECOND;
    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "*delivery materialization held account account-b*retry in 40 ms*");
    wait_for_consecutive_failures (materialization, 5);
    g_test_assert_expected_messages ();

    wyrebox_daemon_delivery_materialization_stop (materialization);
}

static void
test_clean_pass_cancels_retry_and_resets_backoff (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_auto (WyreboxEmlIngestResult) held = { 0 };
    gint64 now = 0;

    seed_unselectable_account_b_inbox (fixture);
    ingest (fixture, "simple-crlf.eml", "delivery-1", "account-b", &held);
    materialization = new_materialization (fixture, fixture->catalog_path);
    use_fast_retries (materialization, &now);

    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "*delivery materialization held account account-b*");
    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry (
        materialization);
    g_test_assert_expected_messages ();
    wait_for_consecutive_failures (materialization, 2);

    make_account_b_inbox_selectable (fixture);
    g_test_expect_message (NULL, G_LOG_LEVEL_MESSAGE,
        "delivery materialization recovered");
    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            materialization, NULL));
    g_test_assert_expected_messages ();

    g_assert_false (wyrebox_daemon_delivery_materialization_is_retry_pending (
            materialization));
    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_OK, 0, 10, NULL);
    g_assert_cmpuint (inbox_uid (fixture->catalog_path, "account-b", &held),
        ==, 1);
    assert_checkpoint (fixture->catalog_path, &held);
}

static void
test_post_ingest_pass_keeps_holds_until_retry (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_auto (WyreboxEmlIngestResult) b1 = { 0 };
    g_auto (WyreboxEmlIngestResult) b2 = { 0 };
    gint64 deadline = 0;
    gint64 now = 0;

    seed_unselectable_account_b_inbox (fixture);
    ingest (fixture, "simple-crlf.eml", "delivery-b1", "account-b", &b1);
    materialization = new_materialization (fixture, fixture->catalog_path);
    use_fast_retries (materialization, &now);

    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "*delivery materialization held account account-b*");
    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry (
        materialization);
    g_test_assert_expected_messages ();
    wait_for_consecutive_failures (materialization, 2);

    make_account_b_inbox_selectable (fixture);
    ingest (fixture, "duplicate-message-id.eml", "delivery-b2", "account-b",
        &b2);
    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry (
        materialization);

    g_assert_cmpuint (account_membership_count (fixture->catalog_path,
        "account-b"), ==, 0);
    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_HELD, 2, 20, "account-b");

    g_test_expect_message (NULL, G_LOG_LEVEL_MESSAGE,
        "delivery materialization recovered");
    deadline = g_get_monotonic_time () + 10 * G_TIME_SPAN_SECOND;
    while (wyrebox_daemon_delivery_materialization_is_retry_pending (
            materialization)) {
        g_assert_cmpint (g_get_monotonic_time (), <, deadline);
        g_main_context_iteration (NULL, TRUE);
    }
    g_test_assert_expected_messages ();

    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_OK, 0, 10, NULL);
    g_assert_cmpuint (inbox_uid (fixture->catalog_path, "account-b", &b1), ==,
        1);
    g_assert_cmpuint (inbox_uid (fixture->catalog_path, "account-b", &b2), ==,
        2);
    assert_checkpoint (fixture->catalog_path, &b2);
}

static void
test_aborted_post_ingest_pass_keeps_holds (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_auto (WyreboxEmlIngestResult) held = { 0 };
    g_auto (WyreboxEmlIngestResult) legacy = { 0 };

    seed_unselectable_account_b_inbox (fixture);
    ingest (fixture, "simple-crlf.eml", "delivery-b1", "account-b", &held);
    materialization = new_materialization (fixture, fixture->catalog_path);

    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "*delivery materialization held account account-b*");
    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry (
        materialization);
    g_test_assert_expected_messages ();

    ingest (fixture, "duplicate-message-id.eml", NULL, NULL, &legacy);
    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "*delivery materialization failed*no account identity*");
    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry (
        materialization);
    g_test_assert_expected_messages ();

    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_RETRYING, 1, 5000,
        "account-b");

    wyrebox_daemon_delivery_materialization_stop (materialization);
}

static void
test_aborted_pass_schedules_retry (Fixture *fixture, gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_auto (WyreboxEmlIngestResult) legacy = { 0 };

    ingest (fixture, "simple-crlf.eml", NULL, NULL, &legacy);
    materialization = new_materialization (fixture, fixture->catalog_path);

    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "*delivery materialization failed*no account identity*"
        "retry in 5000 ms*");
    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry (
        materialization);
    g_test_assert_expected_messages ();

    g_assert_true (wyrebox_daemon_delivery_materialization_is_retry_pending (
            materialization));
    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_RETRYING, 1, 5000, NULL);

    wyrebox_daemon_delivery_materialization_stop (materialization);
}

typedef struct
{
    GPtrArray *calls;
    guint failures_left;
} RefreshRecorder;

static gboolean
record_refresh (const char *account_id, gpointer user_data, GError **error)
{
    RefreshRecorder *recorder = user_data;

    g_ptr_array_add (recorder->calls, g_strdup (account_id));
    if (recorder->failures_left == 0)
        return TRUE;

    recorder->failures_left--;
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
        "refresh failed for %s", account_id);
    return FALSE;
}

static gchar *
take_refresh_calls (RefreshRecorder *recorder)
{
    gchar *calls = NULL;

    g_ptr_array_add (recorder->calls, NULL);
    calls = g_strjoinv (",", (gchar **)recorder->calls->pdata);
    g_ptr_array_set_size (recorder->calls, 0);

    return calls;
}

static void
test_refresh_runs_for_materialized_and_queued_accounts (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_autoptr (GPtrArray) calls = g_ptr_array_new_with_free_func (g_free);
    RefreshRecorder recorder = { calls, 0 };
    g_auto (WyreboxEmlIngestResult) a1 = { 0 };
    g_auto (WyreboxEmlIngestResult) b1 = { 0 };
    g_autofree gchar *first_calls = NULL;
    g_autofree gchar *second_calls = NULL;
    g_autofree gchar *third_calls = NULL;
    g_autoptr (GError) error = NULL;

    seed_unselectable_account_b_inbox (fixture);
    materialization = new_materialization (fixture, fixture->catalog_path);
    wyrebox_daemon_delivery_materialization_set_refresh_func (materialization,
        record_refresh, &recorder, NULL);
    ingest (fixture, "simple-crlf.eml", "delivery-a1", "account-a", &a1);
    ingest (fixture, "duplicate-message-id.eml", "delivery-b1", "account-b",
        &b1);
    wyrebox_daemon_delivery_materialization_queue_refresh (materialization,
        "account-q");
    wyrebox_daemon_delivery_materialization_queue_refresh (materialization,
        "account-b");

    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "*delivery materialization held account account-b*");
    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            materialization, &error));
    g_assert_no_error (error);
    g_test_assert_expected_messages ();
    first_calls = take_refresh_calls (&recorder);
    g_assert_cmpstr (first_calls, ==, "account-a,account-q");

    make_account_b_inbox_selectable (fixture);
    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            materialization, &error));
    g_assert_no_error (error);
    second_calls = take_refresh_calls (&recorder);
    g_assert_cmpstr (second_calls, ==, "account-b");
    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_OK, 0, 5000, NULL);

    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            materialization, &error));
    g_assert_no_error (error);
    third_calls = take_refresh_calls (&recorder);
    g_assert_cmpstr (third_calls, ==, "");

    wyrebox_daemon_delivery_materialization_stop (materialization);
}

static void
test_refresh_failure_holds_account_until_retry (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_autoptr (GPtrArray) calls = g_ptr_array_new_with_free_func (g_free);
    RefreshRecorder recorder = { calls, 1 };
    g_auto (WyreboxEmlIngestResult) a1 = { 0 };
    g_auto (WyreboxEmlIngestResult) a2 = { 0 };
    g_autofree gchar *held_calls = NULL;
    g_autofree gchar *retry_calls = NULL;
    gint64 now = 0;

    materialization = new_materialization (fixture, fixture->catalog_path);
    use_fast_retries (materialization, &now);
    wyrebox_daemon_delivery_materialization_set_refresh_func (materialization,
        record_refresh, &recorder, NULL);
    ingest (fixture, "simple-crlf.eml", "delivery-a1", "account-a", &a1);

    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "*held account account-a at virtual mailbox refresh: "
        "refresh failed for account-a*");
    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry (
        materialization);
    g_test_assert_expected_messages ();
    held_calls = take_refresh_calls (&recorder);
    g_assert_cmpstr (held_calls, ==, "account-a");
    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_HELD, 1, 10,
        "account-a");
    g_assert_true (wyrebox_daemon_delivery_materialization_is_retry_pending (
            materialization));
    g_assert_cmpuint (inbox_uid (fixture->catalog_path, "account-a", &a1), ==,
        1);
    assert_checkpoint (fixture->catalog_path, &a1);

    ingest (fixture, "duplicate-message-id.eml", "delivery-a2", "account-a",
        &a2);
    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry (
        materialization);
    retry_calls = take_refresh_calls (&recorder);
    g_assert_cmpstr (retry_calls, ==, "account-a");
    g_assert_cmpuint (inbox_uid (fixture->catalog_path, "account-a", &a2), ==,
        2);
    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_OK, 0, 10, NULL);
    g_assert_false (wyrebox_daemon_delivery_materialization_is_retry_pending (
            materialization));

    wyrebox_daemon_delivery_materialization_stop (materialization);
}

typedef struct
{
    Fixture *fixture;
    GPtrArray *calls;
    GPtrArray *refresh_calls;
    const WyreboxEmlIngestResult *message;
    guint failures_left;
} ExtractRecorder;

/*
 * Journals one FactsExtracted record for the recorder's message the first
 * time account-a is extracted, as the daemon extraction service would.
 */
static gboolean
record_extract (const char *account_id, guint *out_appended,
    gpointer user_data, GError **error)
{
    ExtractRecorder *recorder = user_data;
    g_auto (WyreboxFactsExtractedPayload) payload = { 0 };
    g_autoptr (GBytes) bytes = NULL;
    guint64 offset = 0;
    guint64 sequence = 0;

    g_ptr_array_add (recorder->calls, g_strdup (account_id));
    *out_appended = 0;
    if (recorder->failures_left > 0) {
        recorder->failures_left--;
        g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
            "extraction failed for %s", account_id);
        return FALSE;
    }

    if (g_strcmp0 (account_id, "account-a") != 0 ||
        query_catalog_uint64 (recorder->fixture->catalog_path,
        "SELECT COUNT(*) FROM message_fact_extractions;") > 0)
        return TRUE;

    payload.account_id = g_strdup (account_id);
    payload.message_id = g_strdup_printf ("journal:%" G_GUINT64_FORMAT ":%"
            G_GUINT64_FORMAT, recorder->message->journal_offset,
            recorder->message->journal_sequence);
    payload.extracted_at_unix_us = 1;
    bytes = wyrebox_facts_extracted_payload_encode (&payload, error);
    if (bytes == NULL ||
        !wyrebox_journal_writer_append (recorder->fixture->writer,
        WYREBOX_JOURNAL_EVENT_FACTS_EXTRACTED, bytes, &offset, &sequence,
        error))
        return FALSE;

    *out_appended = 1;
    return TRUE;
}

static gboolean
record_refresh_after_extract (const char *account_id, gpointer user_data,
    GError **error)
{
    ExtractRecorder *recorder = user_data;
    g_autofree gchar *call = g_strdup_printf ("%s:%" G_GUINT64_FORMAT,
            account_id, query_catalog_uint64 (recorder->fixture->catalog_path,
            "SELECT COUNT(*) FROM message_fact_extractions;"));

    g_ptr_array_add (recorder->refresh_calls, g_steal_pointer (&call));
    return TRUE;
}

static gchar *
take_calls (GPtrArray *calls)
{
    gchar *joined = NULL;

    g_ptr_array_add (calls, NULL);
    joined = g_strjoinv (",", (gchar **)calls->pdata);
    g_ptr_array_set_size (calls, 0);

    return joined;
}

static void
test_extraction_is_materialized_before_refresh (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_autoptr (GPtrArray) calls = g_ptr_array_new_with_free_func (g_free);
    g_autoptr (GPtrArray) refresh_calls =
        g_ptr_array_new_with_free_func (g_free);
    g_auto (WyreboxEmlIngestResult) a1 = { 0 };
    ExtractRecorder recorder = { fixture, calls, refresh_calls, &a1, 0 };
    g_autofree gchar *extracted = NULL;
    g_autofree gchar *refreshed = NULL;
    g_autoptr (GError) error = NULL;

    materialization = new_materialization (fixture, fixture->catalog_path);
    wyrebox_daemon_delivery_materialization_set_extract_func (materialization,
        record_extract, &recorder, NULL);
    wyrebox_daemon_delivery_materialization_set_refresh_func (materialization,
        record_refresh_after_extract, &recorder, NULL);
    ingest (fixture, "simple-crlf.eml", "delivery-a1", "account-a", &a1);
    wyrebox_daemon_delivery_materialization_queue_refresh (materialization,
        "account-q");

    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            materialization, &error));
    g_assert_no_error (error);
    extracted = take_calls (calls);
    refreshed = take_calls (refresh_calls);
    g_assert_cmpstr (extracted, ==, "account-a,account-q");
    g_assert_cmpstr (refreshed, ==, "account-a:1,account-q:1");
    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_OK, 0, 5000, NULL);

    g_clear_pointer (&extracted, g_free);
    g_clear_pointer (&refreshed, g_free);
    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            materialization, &error));
    g_assert_no_error (error);
    extracted = take_calls (calls);
    refreshed = take_calls (refresh_calls);
    g_assert_cmpstr (extracted, ==, "");
    g_assert_cmpstr (refreshed, ==, "");

    wyrebox_daemon_delivery_materialization_stop (materialization);
}

static void
test_extraction_failure_holds_account_until_retry (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_autoptr (GPtrArray) calls = g_ptr_array_new_with_free_func (g_free);
    g_autoptr (GPtrArray) refresh_calls =
        g_ptr_array_new_with_free_func (g_free);
    g_auto (WyreboxEmlIngestResult) a1 = { 0 };
    ExtractRecorder recorder = { fixture, calls, refresh_calls, &a1, 1 };
    g_autofree gchar *refreshed = NULL;
    gint64 now = 0;

    materialization = new_materialization (fixture, fixture->catalog_path);
    use_fast_retries (materialization, &now);
    wyrebox_daemon_delivery_materialization_set_extract_func (materialization,
        record_extract, &recorder, NULL);
    wyrebox_daemon_delivery_materialization_set_refresh_func (materialization,
        record_refresh_after_extract, &recorder, NULL);
    ingest (fixture, "simple-crlf.eml", "delivery-a1", "account-a", &a1);

    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "*held account account-a at virtual mailbox refresh: "
        "fact extraction failed: extraction failed for account-a*");
    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry (
        materialization);
    g_test_assert_expected_messages ();
    refreshed = take_calls (refresh_calls);
    g_assert_cmpstr (refreshed, ==, "");
    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_HELD, 1, 10,
        "account-a");
    g_assert_cmpuint (inbox_uid (fixture->catalog_path, "account-a", &a1), ==,
        1);

    while (wyrebox_daemon_delivery_materialization_is_retry_pending (
            materialization))
        g_main_context_iteration (NULL, TRUE);
    g_clear_pointer (&refreshed, g_free);
    refreshed = take_calls (refresh_calls);
    g_assert_cmpstr (refreshed, ==, "account-a:1");
    assert_status (materialization,
        WYREBOX_DAEMON_DELIVERY_MATERIALIZATION_STATE_OK, 0, 10, NULL);

    wyrebox_daemon_delivery_materialization_stop (materialization);
}

static void
test_resolve_inbox_id_falls_back_then_uses_row (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_auto (WyreboxEmlIngestResult) first = { 0 };
    g_autoptr (GError) error = NULL;
    g_autofree gchar *fallback = NULL;
    g_autofree gchar *before = NULL;
    g_autofree gchar *after = NULL;
    g_autofree gchar *seeded = NULL;

    fallback = wyrebox_delivery_materializer_inbox_fallback_id ("account-1");
    g_assert_cmpstr (fallback, ==, "inbox:account-1");

    materialization = new_materialization (fixture, fixture->catalog_path);
    g_assert_true (wyrebox_daemon_delivery_materialization_resolve_inbox_id (
            materialization, "account-1", &before, &error));
    g_assert_no_error (error);
    g_assert_cmpstr (before, ==, "inbox:account-1");

    ingest (fixture, "simple-crlf.eml", "delivery-1", "account-1", &first);
    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            materialization, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_delivery_materialization_resolve_inbox_id (
            materialization, "account-1", &after, &error));
    g_assert_no_error (error);
    g_assert_cmpstr (after, ==, "inbox:account-1");
    g_assert_cmpuint (query_catalog_uint64 (fixture->catalog_path,
        "SELECT COUNT(*) FROM mailboxes WHERE account_id = 'account-1' "
        "AND imap_name = 'INBOX' AND mailbox_id = 'inbox:account-1';"),
        ==, 1);

    /* A seeded INBOX row with another id is what the helper returns. */
    seed_unselectable_account_b_inbox (fixture);
    g_assert_true (wyrebox_daemon_delivery_materialization_resolve_inbox_id (
            materialization, "account-b", &seeded, &error));
    g_assert_no_error (error);
    g_assert_cmpstr (seeded, ==, "inbox-b");
}

static void
test_list_mailboxes_returns_every_row (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_auto (WyreboxEmlIngestResult) first = { 0 };
    g_autoptr (GPtrArray) mailboxes = NULL;
    g_autoptr (GError) error = NULL;
    const WyreboxDeliveryMaterializerMailboxKey *key = NULL;

    materialization = new_materialization (fixture, fixture->catalog_path);
    g_assert_true (wyrebox_daemon_delivery_materialization_list_mailboxes (
            materialization, &mailboxes, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (mailboxes->len, ==, 0);
    g_clear_pointer (&mailboxes, g_ptr_array_unref);

    seed_unselectable_account_b_inbox (fixture);
    ingest (fixture, "simple-crlf.eml", "delivery-1", "account-1", &first);
    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            materialization, &error));
    g_assert_no_error (error);

    g_assert_true (wyrebox_daemon_delivery_materialization_list_mailboxes (
            materialization, &mailboxes, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (mailboxes->len, ==, 2);
    key = g_ptr_array_index (mailboxes, 0);
    g_assert_cmpstr (key->account_id, ==, "account-1");
    g_assert_cmpstr (key->mailbox_id, ==, "inbox:account-1");
    key = g_ptr_array_index (mailboxes, 1);
    g_assert_cmpstr (key->account_id, ==, "account-b");
    g_assert_cmpstr (key->mailbox_id, ==, "inbox-b");
}

static void
test_list_derived_views_returns_every_row (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_autoptr (GPtrArray) views = NULL;
    g_autoptr (GError) error = NULL;
    const WyreboxDeliveryMaterializerMailboxKey *key = NULL;

    materialization = new_materialization (fixture, fixture->catalog_path);
    g_assert_true (wyrebox_daemon_delivery_materialization_list_derived_views (
            materialization, &views, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (views->len, ==, 0);
    g_clear_pointer (&views, g_ptr_array_unref);

    exec_catalog_sql (fixture->catalog_path,
        "INSERT INTO accounts (account_id) VALUES ('account-a'), "
        "('account-b');");
    exec_catalog_sql (fixture->catalog_path,
        "INSERT INTO derived_views (view_id, account_id, imap_name, "
        "definition_ref, is_selectable, is_visible) VALUES "
        "('view-2', 'account-b', 'Two', 'wirelog:view-2', TRUE, TRUE), "
        "('view-1', 'account-a', 'One', 'wirelog:view-1', TRUE, TRUE);");

    g_assert_true (wyrebox_daemon_delivery_materialization_list_derived_views (
            materialization, &views, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (views->len, ==, 2);
    key = g_ptr_array_index (views, 0);
    g_assert_cmpstr (key->account_id, ==, "account-a");
    g_assert_cmpstr (key->mailbox_id, ==, "view-1");
    key = g_ptr_array_index (views, 1);
    g_assert_cmpstr (key->account_id, ==, "account-b");
    g_assert_cmpstr (key->mailbox_id, ==, "view-2");
}

static gboolean
exclusive_returns (gpointer user_data, GError **error)
{
    gboolean *ran = user_data;

    (void)error;
    *ran = TRUE;
    return TRUE;
}

static gboolean
exclusive_fails (gpointer user_data, GError **error)
{
    (void)user_data;
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_BUSY, "exclusive failure");
    return FALSE;
}

static void
test_run_exclusive_propagates_result (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_autoptr (GError) error = NULL;
    gboolean ran = FALSE;

    materialization = new_materialization (fixture, fixture->catalog_path);
    g_assert_true (wyrebox_daemon_delivery_materialization_run_exclusive (
            materialization, exclusive_returns, &ran, &error));
    g_assert_no_error (error);
    g_assert_true (ran);

    g_assert_false (wyrebox_daemon_delivery_materialization_run_exclusive (
            materialization, exclusive_fails, NULL, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_BUSY);
    g_clear_error (&error);

    /* A failed function still releases the lock. */
    ran = FALSE;
    g_assert_true (wyrebox_daemon_delivery_materialization_run_exclusive (
            materialization, exclusive_returns, &ran, &error));
    g_assert_no_error (error);
    g_assert_true (ran);
}

typedef struct
{
    WyreboxDaemonDeliveryMaterialization *materialization;
    GThread *contender;
    GMutex mutex;
    GCond cond;
    gboolean contender_started;
    gint contender_done;
    gboolean done_while_held;
} ExclusiveContention;

static gpointer
contend_for_lock (gpointer user_data)
{
    ExclusiveContention *contention = user_data;
    g_autoptr (GPtrArray) mailboxes = NULL;
    g_autoptr (GError) error = NULL;

    g_mutex_lock (&contention->mutex);
    contention->contender_started = TRUE;
    g_cond_signal (&contention->cond);
    g_mutex_unlock (&contention->mutex);

    g_assert_true (wyrebox_daemon_delivery_materialization_list_mailboxes (
            contention->materialization, &mailboxes, &error));
    g_assert_no_error (error);
    g_atomic_int_set (&contention->contender_done, 1);

    return NULL;
}

static gboolean
exclusive_with_contender (gpointer user_data, GError **error)
{
    ExclusiveContention *contention = user_data;

    (void)error;
    contention->contender = g_thread_new ("contender", contend_for_lock,
            contention);

    g_mutex_lock (&contention->mutex);
    while (!contention->contender_started)
        g_cond_wait (&contention->cond, &contention->mutex);
    g_mutex_unlock (&contention->mutex);

    /*
     * Give the contender time to run. With the lock held it cannot finish,
     * so this only weakens detection and never fails a correct build.
     */
    g_usleep (50 * G_TIME_SPAN_MILLISECOND);
    contention->done_while_held =
        g_atomic_int_get (&contention->contender_done) != 0;

    return TRUE;
}

static void
test_run_exclusive_serializes_with_locked_operations (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_autoptr (GError) error = NULL;
    ExclusiveContention contention = { 0 };

    materialization = new_materialization (fixture, fixture->catalog_path);
    contention.materialization = materialization;
    g_mutex_init (&contention.mutex);
    g_cond_init (&contention.cond);

    g_assert_true (wyrebox_daemon_delivery_materialization_run_exclusive (
            materialization, exclusive_with_contender, &contention, &error));
    g_assert_no_error (error);
    g_assert_false (contention.done_while_held);

    g_thread_join (g_steal_pointer (&contention.contender));
    g_assert_cmpint (g_atomic_int_get (&contention.contender_done), ==, 1);

    g_cond_clear (&contention.cond);
    g_mutex_clear (&contention.mutex);
}

int
main (int argc, char **argv)
{
    g_test_init (&argc, &argv, NULL);

    g_test_add ("/daemon/delivery-materialization/"
        "resolve-inbox-id-falls-back-then-uses-row",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_resolve_inbox_id_falls_back_then_uses_row,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/list-mailboxes",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_list_mailboxes_returns_every_row,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/list-derived-views",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_list_derived_views_returns_every_row,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/"
        "run-exclusive-propagates-result",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_run_exclusive_propagates_result,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/"
        "run-exclusive-serializes-with-locked-operations",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_run_exclusive_serializes_with_locked_operations,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);

    g_test_add ("/daemon/delivery-materialization/"
        "refresh-materialized-and-queued-accounts",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_refresh_runs_for_materialized_and_queued_accounts,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/"
        "refresh-failure-holds-account-until-retry",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_refresh_failure_holds_account_until_retry,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);

    g_test_add ("/daemon/delivery-materialization/"
        "extraction-materialized-before-refresh",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_extraction_is_materialized_before_refresh,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/"
        "extraction-failure-holds-account-until-retry",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_extraction_failure_holds_account_until_retry,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/catch-up-into-account-inbox",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_catch_up_materializes_into_account_inbox,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/ignores-past-durable-end",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_catch_up_ignores_bytes_past_durable_end,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/retry-after-failed-run",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_retry_resumes_after_failed_run,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/"
        "pre-checkpoint-records-need-no-account",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_records_before_checkpoint_need_no_account,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/"
        "pending-record-without-account-fails",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_pending_record_without_account_fails,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/"
        "stop-cancels-retry-and-releases-reference",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_stop_cancels_retry_and_releases_reference,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/"
        "catch-up-with-held-account-schedules-retry",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_catch_up_with_held_account_schedules_retry,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/"
        "held-account-does-not-block-later-deliveries",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_held_account_does_not_block_later_deliveries,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add (
        "/daemon/delivery-materialization/retry-backoff-doubles-and-caps",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_retry_backoff_doubles_and_caps,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/"
        "clean-pass-cancels-retry-and-resets-backoff",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_clean_pass_cancels_retry_and_resets_backoff,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/"
        "post-ingest-pass-keeps-holds-until-retry",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_post_ingest_pass_keeps_holds_until_retry,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/"
        "aborted-post-ingest-pass-keeps-holds",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_aborted_post_ingest_pass_keeps_holds,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/"
        "inbox-case-variants-hold-account",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_inbox_case_variants_hold_account,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);
    g_test_add ("/daemon/delivery-materialization/aborted-pass-schedules-retry",
        Fixture, NULL, (void (*)(Fixture *, gconstpointer)) fixture_set_up,
        test_aborted_pass_schedules_retry,
        (void (*)(Fixture *, gconstpointer)) fixture_tear_down);

    return g_test_run ();
}
