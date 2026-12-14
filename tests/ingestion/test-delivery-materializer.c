#include "wyrebox-delivery-materializer.h"
#include "wyrebox-delivery-projection.h"
#include "wyrebox-duckdb-shared.h"
#include "wyrebox-mailbox-identity-assigned-payload.h"
#include "wyrebox-message-appended-payload.h"
#include "wyrebox-schema-metadata-store.h"
#include "wyrebox-schema-migration.h"

#include <duckdb.h>
#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>

typedef char *TestDuckdbOwnedString;

typedef struct
{
    duckdb_database database;
    duckdb_connection connection;
} TestDuckdbFixture;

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

static GBytes *
load_fixture_bytes (const char *fixture_dir, const char *name)
{
    g_autoptr (GError) error = NULL;
    g_autofree char *path = g_build_filename (fixture_dir, name, NULL);
    g_autofree char *contents = NULL;
    gsize length = 0;

    g_assert_true (g_file_get_contents (path, &contents, &length, &error));
    g_assert_no_error (error);

    return g_bytes_new_take (g_steal_pointer (&contents), length);
}

static void
duckdb_result_clear (duckdb_result *result)
{
    duckdb_destroy_result (result);
}

/* *INDENT-OFF* */
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (duckdb_result, duckdb_result_clear)
/* *INDENT-ON* */

static void
duckdb_owned_string_clear (char **value)
{
    if (value != NULL && *value != NULL)
        duckdb_free (*value);
}

/* *INDENT-OFF* */
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (TestDuckdbOwnedString,
    duckdb_owned_string_clear)
/* *INDENT-ON* */

static void
projection_record_free (gpointer data)
{
    WyreboxDeliveryProjectionRecord *record = data;

    if (record == NULL)
        return;

    wyrebox_delivery_projection_record_clear (record);
    g_free (record);
}

static WyreboxDeliveryProjectionRecord *
append_projection_record (WyreboxDeliveryProjectionList *projection,
    const gchar *object_key, guint64 size_bytes, guint64 internal_date_unix_us,
    guint64 journal_offset, guint64 journal_sequence)
{
    WyreboxDeliveryProjectionRecord *record = NULL;

    if (projection->records == NULL)
        projection->records =
            g_ptr_array_new_with_free_func (projection_record_free);

    record = g_new0 (WyreboxDeliveryProjectionRecord, 1);
    record->object_key = g_strdup (object_key);
    record->size_bytes = size_bytes;
    record->internal_date_unix_us = internal_date_unix_us;
    record->journal_offset = journal_offset;
    record->journal_sequence = journal_sequence;

    g_ptr_array_add (projection->records, record);
    return record;
}

static WyreboxDeliveryProjectionRecord *
append_projection_record_with_headers (WyreboxDeliveryProjectionList
    *projection, const gchar *object_key, guint64 size_bytes,
    guint64 internal_date_unix_us, guint64 journal_offset,
    guint64 journal_sequence, const gchar *rfc_message_id,
    guint duplicate_message_id_count, const gchar *subject,
    const gchar *from_addr, const gchar *to_addr, const gchar *cc_addr,
    const gchar *bcc_addr, const gchar *date_raw)
{
    WyreboxDeliveryProjectionRecord *record = NULL;

    record = append_projection_record (projection, object_key, size_bytes,
            internal_date_unix_us, journal_offset, journal_sequence);
    record->rfc_message_id = g_strdup (rfc_message_id);
    record->duplicate_message_id_count = duplicate_message_id_count;
    record->subject = g_strdup (subject);
    record->from = g_strdup (from_addr);
    record->to = g_strdup (to_addr);
    record->cc = g_strdup (cc_addr);
    record->bcc = g_strdup (bcc_addr);
    record->date_raw = g_strdup (date_raw);
    return record;
}

static void
append_projection_record_with_headers_and_spans (WyreboxDeliveryProjectionList
    *projection, const gchar *object_key, guint64 size_bytes,
    guint64 internal_date_unix_us, guint64 journal_offset,
    guint64 journal_sequence, const gchar *rfc_message_id,
    guint duplicate_message_id_count, const gchar *subject,
    const gchar *from_addr, const gchar *to_addr, const gchar *cc_addr,
    const gchar *bcc_addr, const gchar *date_raw,
    gboolean has_message_id_span, guint64 message_id_span_start,
    guint64 message_id_span_end, gboolean has_subject_span,
    guint64 subject_span_start, guint64 subject_span_end)
{
    WyreboxDeliveryProjectionRecord *record = NULL;

    record = append_projection_record_with_headers (projection, object_key,
            size_bytes, internal_date_unix_us, journal_offset, journal_sequence,
            rfc_message_id, duplicate_message_id_count, subject, from_addr,
            to_addr,
            cc_addr, bcc_addr, date_raw);
    record->message_id_span_valid = has_message_id_span;
    record->message_id_span_start = message_id_span_start;
    record->message_id_span_end = message_id_span_end;
    record->subject_span_valid = has_subject_span;
    record->subject_span_start = subject_span_start;
    record->subject_span_end = subject_span_end;
}

static gchar *
create_bootstrap_catalog (void)
{
    g_autofree gchar *dir = NULL;
    g_autofree gchar *path = NULL;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;

    dir = g_dir_make_tmp ("wyrebox-delivery-materializer-XXXXXX", &error);
    g_assert_no_error (error);
    g_assert_nonnull (dir);

    path = g_build_filename (dir, "catalog.duckdb", NULL);
    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_LEGACY_BOOTSTRAP,
            0, 1, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_ATTRIBUTE_TABLES,
            wyrebox_schema_migration_get_first_supported_schema_version (), 2,
            &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_HEADER_TABLE,
            2, 3, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_HEADER_SENDER_DOMAIN,
            5, 6, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_HEADER_DATE_UNIX_US,
            6, wyrebox_schema_migration_get_current_schema_version (), &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_HEADER_PROVENANCE_SPANS,
            8, wyrebox_schema_migration_get_current_schema_version (), &error));
    g_assert_no_error (error);

    return g_steal_pointer (&path);
}

static void
remove_catalog (const gchar *path)
{
    g_autofree gchar *dir = g_path_get_dirname (path);

    remove_tree (dir);
}

static void
open_duckdb_fixture (const gchar *path, TestDuckdbFixture *fixture)
{
    g_assert_cmpint (duckdb_open (path, &fixture->database), ==, DuckDBSuccess);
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

static guint64
query_uint64 (duckdb_connection connection, const gchar *sql)
{
    g_auto (duckdb_result) result = { 0 };

    g_assert_cmpint (duckdb_query (connection, sql, &result), ==,
        DuckDBSuccess);
    g_assert_cmpuint (duckdb_column_count (&result), ==, 1);
    g_assert_cmpuint (duckdb_row_count (&result), ==, 1);
    g_assert_false (duckdb_value_is_null (&result, 0, 0));

    return (guint64)duckdb_value_uint64 (&result, 0, 0);
}

static gchar *
query_string (duckdb_connection connection, const gchar *sql)
{
    g_auto (duckdb_result) result = { 0 };
    g_auto (TestDuckdbOwnedString) value = NULL;

    g_assert_cmpint (duckdb_query (connection, sql, &result), ==,
        DuckDBSuccess);
    g_assert_cmpuint (duckdb_column_count (&result), ==, 1);
    g_assert_cmpuint (duckdb_row_count (&result), ==, 1);
    g_assert_false (duckdb_value_is_null (&result, 0, 0));

    value = duckdb_value_varchar (&result, 0, 0);
    return g_strdup (value);
}

static void
assert_query_string (duckdb_connection connection, const gchar *sql,
    const gchar *expected)
{
    g_autofree gchar *actual = query_string (connection, sql);
    g_assert_cmpstr (actual, ==, expected);
}

static gboolean
query_is_null (duckdb_connection connection, const gchar *sql)
{
    g_auto (duckdb_result) result = { 0 };

    g_assert_cmpint (duckdb_query (connection, sql, &result), ==,
        DuckDBSuccess);
    g_assert_cmpuint (duckdb_column_count (&result), ==, 1);
    g_assert_cmpuint (duckdb_row_count (&result), ==, 1);

    return duckdb_value_is_null (&result, 0, 0);
}

static void
execute_sql (duckdb_connection connection, const gchar *sql)
{
    g_auto (duckdb_result) result = { 0 };

    g_assert_cmpint (duckdb_query (connection, sql, &result), ==,
        DuckDBSuccess);
}

static void
assert_table_count (duckdb_connection connection, const gchar *table,
    guint64 expected)
{
    g_autofree gchar *sql = g_strdup_printf ("SELECT COUNT(*) FROM %s;", table);

    g_assert_cmpuint (query_uint64 (connection, sql), ==, expected);
}

static void
assert_materialization_checkpoint (duckdb_connection connection,
    guint64 expected_offset, guint64 expected_sequence)
{
    g_assert_cmpuint (query_uint64 (connection,
        "SELECT COUNT(*) FROM materialization_checkpoint WHERE "
        "checkpoint_key = 'materialization';"), ==, 1);
    g_assert_cmpuint (query_uint64 (connection,
        "SELECT journal_offset FROM materialization_checkpoint WHERE "
        "checkpoint_key = 'materialization';"), ==, expected_offset);
    g_assert_cmpuint (query_uint64 (connection,
        "SELECT journal_sequence FROM materialization_checkpoint WHERE "
        "checkpoint_key = 'materialization';"), ==, expected_sequence);
}

static void
assert_apply_to_inbox_fails_invalid_data (const gchar *path,
    const WyreboxDeliveryProjectionList *projection)
{
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;

    materializer = wyrebox_delivery_materializer_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (materializer);
    g_assert_false (wyrebox_delivery_materializer_apply_to_mailbox (
            materializer,
            "account-1", "mailbox-inbox", "INBOX", projection, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
}

static void
apply_projection_to_inbox (const gchar *path,
    const WyreboxDeliveryProjectionList *projection)
{
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;

    materializer = wyrebox_delivery_materializer_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (materializer);
    g_assert_true (wyrebox_delivery_materializer_apply_to_mailbox (materializer,
        "account-1", "mailbox-inbox", "INBOX", projection, &error));
    g_assert_no_error (error);
}

static void
test_divergent_mailbox_conflict_rolls_back (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "INSERT INTO mailboxes ("
        "mailbox_id, account_id, imap_name, is_selectable, is_visible"
        ") VALUES ('mailbox-other', 'account-1', 'INBOX', TRUE, TRUE);");
    close_duckdb_fixture (&duckdb);

    assert_apply_to_inbox_fails_invalid_data (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "accounts", 0);
    assert_table_count (duckdb.connection, "mailboxes", 1);
    assert_table_count (duckdb.connection, "mailbox_uid_state", 0);
    assert_table_count (duckdb.connection, "objects", 0);
    assert_table_count (duckdb.connection, "messages", 0);
    assert_table_count (duckdb.connection, "message_headers", 0);
    assert_table_count (duckdb.connection, "mailbox_memberships", 0);
    assert_query_string (duckdb.connection,
        "SELECT mailbox_id FROM mailboxes WHERE account_id = 'account-1' "
        "AND imap_name = 'INBOX';", "mailbox-other");
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_divergent_object_conflict_rolls_back (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "INSERT INTO objects (object_id, size_bytes) "
        "VALUES ('sha256:first', 999);");
    close_duckdb_fixture (&duckdb);

    assert_apply_to_inbox_fails_invalid_data (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "accounts", 0);
    assert_table_count (duckdb.connection, "mailboxes", 0);
    assert_table_count (duckdb.connection, "mailbox_uid_state", 0);
    assert_table_count (duckdb.connection, "objects", 1);
    assert_table_count (duckdb.connection, "messages", 0);
    assert_table_count (duckdb.connection, "mailbox_memberships", 0);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT size_bytes FROM objects WHERE object_id = 'sha256:first';"),
        ==, 999);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_divergent_message_conflict_rolls_back (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "INSERT INTO objects (object_id, size_bytes) "
        "VALUES ('sha256:wrong', 999);");
    execute_sql (duckdb.connection,
        "INSERT INTO messages ("
        "message_id, account_id, object_id, journal_offset, journal_sequence"
        ") VALUES ('journal:11:1', 'account-other', 'sha256:wrong', 11, 1);");
    close_duckdb_fixture (&duckdb);

    assert_apply_to_inbox_fails_invalid_data (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "accounts", 0);
    assert_table_count (duckdb.connection, "mailboxes", 0);
    assert_table_count (duckdb.connection, "mailbox_uid_state", 0);
    assert_table_count (duckdb.connection, "objects", 1);
    assert_table_count (duckdb.connection, "messages", 1);
    assert_table_count (duckdb.connection, "mailbox_memberships", 0);
    assert_query_string (duckdb.connection,
        "SELECT object_id FROM messages WHERE message_id = 'journal:11:1';",
        "sha256:wrong");
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_divergent_message_headers_conflict_rolls_back (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record_with_headers (&projection, "sha256:first",
        101, 1001, 11, 1, "<first@example.test>", 0, "Correct subject",
        "sender@example.test", "to@example.test", NULL, NULL,
        "Fri, 12 Jun 2026 10:00:00 +0000");

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "INSERT INTO objects (object_id, size_bytes) "
        "VALUES ('sha256:first', 101);");
    execute_sql (duckdb.connection,
        "INSERT INTO messages ("
        "message_id, account_id, object_id, journal_offset, journal_sequence"
        ") VALUES ('journal:11:1', 'account-1', 'sha256:first', 11, 1);");
    execute_sql (duckdb.connection,
        "INSERT INTO message_headers ("
        "message_id, rfc_message_id, duplicate_message_id_count, subject, "
        "from_addr, to_addr, journal_offset, journal_sequence"
        ") VALUES ("
        "'journal:11:1', '<first@example.test>', 0, 'Wrong subject', "
        "'sender@example.test', 'to@example.test', 11, 1);");
    close_duckdb_fixture (&duckdb);

    assert_apply_to_inbox_fails_invalid_data (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "accounts", 0);
    assert_table_count (duckdb.connection, "mailboxes", 0);
    assert_table_count (duckdb.connection, "mailbox_uid_state", 0);
    assert_table_count (duckdb.connection, "objects", 1);
    assert_table_count (duckdb.connection, "messages", 1);
    assert_table_count (duckdb.connection, "message_headers", 1);
    assert_table_count (duckdb.connection, "mailbox_memberships", 0);
    assert_query_string (duckdb.connection,
        "SELECT subject FROM message_headers WHERE "
        "message_id = 'journal:11:1';", "Wrong subject");
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_divergent_membership_conflict_rolls_back (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "INSERT INTO objects (object_id, size_bytes) "
        "VALUES ('sha256:first', 101);");
    execute_sql (duckdb.connection,
        "INSERT INTO messages ("
        "message_id, account_id, object_id, journal_offset, journal_sequence"
        ") VALUES ('journal:11:1', 'account-1', 'sha256:first', 11, 1);");
    execute_sql (duckdb.connection,
        "INSERT INTO mailbox_memberships ("
        "membership_id, account_id, mailbox_id, message_id, uid, "
        "internal_date_unix_us, journal_offset, journal_sequence, is_visible"
        ") VALUES ("
        "'mailbox:mailbox-inbox:journal:11:1', "
        "'account-1', 'mailbox-inbox', 'journal:11:1', 7, "
        "9999, 11, 1, TRUE);");
    close_duckdb_fixture (&duckdb);

    assert_apply_to_inbox_fails_invalid_data (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "accounts", 0);
    assert_table_count (duckdb.connection, "mailboxes", 0);
    assert_table_count (duckdb.connection, "mailbox_uid_state", 0);
    assert_table_count (duckdb.connection, "objects", 1);
    assert_table_count (duckdb.connection, "messages", 1);
    assert_table_count (duckdb.connection, "mailbox_memberships", 1);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT internal_date_unix_us FROM mailbox_memberships WHERE "
        "membership_id = 'mailbox:mailbox-inbox:journal:11:1';"), ==, 9999);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_existing_membership_uid_is_preserved (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "INSERT INTO objects (object_id, size_bytes) "
        "VALUES ('sha256:first', 101);");
    execute_sql (duckdb.connection,
        "INSERT INTO messages ("
        "message_id, account_id, object_id, journal_offset, journal_sequence"
        ") VALUES ('journal:11:1', 'account-1', 'sha256:first', 11, 1);");
    execute_sql (duckdb.connection,
        "INSERT INTO mailbox_memberships ("
        "membership_id, account_id, mailbox_id, message_id, uid, "
        "internal_date_unix_us, journal_offset, journal_sequence, is_visible"
        ") VALUES ("
        "'mailbox:mailbox-inbox:journal:11:1', "
        "'account-1', 'mailbox-inbox', 'journal:11:1', 2, "
        "1001, 11, 1, TRUE);");
    execute_sql (duckdb.connection,
        "INSERT INTO mailbox_uid_state ("
        "account_id, namespace_kind, namespace_id, uidnext, uidvalidity"
        ") VALUES ('account-1', 'mailbox', 'mailbox-inbox', 3, 1);");
    close_duckdb_fixture (&duckdb);

    apply_projection_to_inbox (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "accounts", 1);
    assert_table_count (duckdb.connection, "mailboxes", 1);
    assert_table_count (duckdb.connection, "mailbox_uid_state", 1);
    assert_table_count (duckdb.connection, "objects", 1);
    assert_table_count (duckdb.connection, "messages", 1);
    assert_table_count (duckdb.connection, "mailbox_memberships", 1);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uid FROM mailbox_memberships WHERE "
        "membership_id = 'mailbox:mailbox-inbox:journal:11:1';"), ==, 2);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uidnext FROM mailbox_uid_state WHERE "
        "account_id = 'account-1' AND namespace_kind = 'mailbox' "
        "AND namespace_id = 'mailbox-inbox';"), ==, 3);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_wrong_uidvalidity_rolls_back (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "INSERT INTO mailbox_uid_state ("
        "account_id, namespace_kind, namespace_id, uidnext, uidvalidity"
        ") VALUES ('account-1', 'mailbox', 'mailbox-inbox', 1, 2);");
    close_duckdb_fixture (&duckdb);

    assert_apply_to_inbox_fails_invalid_data (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "accounts", 0);
    assert_table_count (duckdb.connection, "mailboxes", 0);
    assert_table_count (duckdb.connection, "mailbox_uid_state", 1);
    assert_table_count (duckdb.connection, "objects", 0);
    assert_table_count (duckdb.connection, "messages", 0);
    assert_table_count (duckdb.connection, "mailbox_memberships", 0);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uidvalidity FROM mailbox_uid_state WHERE "
        "account_id = 'account-1' AND namespace_kind = 'mailbox' "
        "AND namespace_id = 'mailbox-inbox';"), ==, 2);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_stale_uidnext_rolls_back (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:second", 202, 1002, 22, 2);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "INSERT INTO objects (object_id, size_bytes) "
        "VALUES ('sha256:first', 101);");
    execute_sql (duckdb.connection,
        "INSERT INTO messages ("
        "message_id, account_id, object_id, journal_offset, journal_sequence"
        ") VALUES ('journal:11:1', 'account-1', 'sha256:first', 11, 1);");
    execute_sql (duckdb.connection,
        "INSERT INTO mailbox_memberships ("
        "membership_id, account_id, mailbox_id, message_id, uid, "
        "internal_date_unix_us, journal_offset, journal_sequence, is_visible"
        ") VALUES ("
        "'mailbox:mailbox-inbox:journal:11:1', "
        "'account-1', 'mailbox-inbox', 'journal:11:1', 2, "
        "1001, 11, 1, TRUE);");
    execute_sql (duckdb.connection,
        "INSERT INTO mailbox_uid_state ("
        "account_id, namespace_kind, namespace_id, uidnext, uidvalidity"
        ") VALUES ('account-1', 'mailbox', 'mailbox-inbox', 2, 1);");
    close_duckdb_fixture (&duckdb);

    assert_apply_to_inbox_fails_invalid_data (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "accounts", 0);
    assert_table_count (duckdb.connection, "mailboxes", 0);
    assert_table_count (duckdb.connection, "mailbox_uid_state", 1);
    assert_table_count (duckdb.connection, "objects", 1);
    assert_table_count (duckdb.connection, "messages", 1);
    assert_table_count (duckdb.connection, "mailbox_memberships", 1);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uidnext FROM mailbox_uid_state WHERE "
        "account_id = 'account-1' AND namespace_kind = 'mailbox' "
        "AND namespace_id = 'mailbox-inbox';"), ==, 2);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uid FROM mailbox_memberships WHERE "
        "membership_id = 'mailbox:mailbox-inbox:journal:11:1';"), ==, 2);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_happy_path_materializes_inbox (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };
    g_autofree gchar *first_message_id = NULL;
    g_autofree gchar *first_membership_id = NULL;

    append_projection_record_with_headers (&projection, "sha256:first",
        101, 1001, 11, 1, "<first@example.test>", 0, "First subject",
        "sender@example.test", "to@example.test", "cc@example.test",
        "bcc@example.test", "Fri, 12 Jun 2026 10:00:00 +0000");
    append_projection_record_with_headers (&projection, "sha256:second",
        202, 1002, 22, 2, NULL, 2, "Missing id subject",
        "missing@example.test", "receiver@example.test", NULL, NULL,
        "Fri, 12 Jun 2026 10:01:00 +0000");

    apply_projection_to_inbox (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "accounts", 1);
    assert_table_count (duckdb.connection, "mailboxes", 1);
    assert_table_count (duckdb.connection, "mailbox_uid_state", 1);
    assert_table_count (duckdb.connection, "objects", 2);
    assert_table_count (duckdb.connection, "messages", 2);
    assert_table_count (duckdb.connection, "message_headers", 2);
    assert_table_count (duckdb.connection, "mailbox_memberships", 2);
    assert_table_count (duckdb.connection, "message_flags", 0);
    assert_table_count (duckdb.connection, "message_keywords", 0);
    assert_materialization_checkpoint (duckdb.connection, 22, 2);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uidnext FROM mailbox_uid_state WHERE "
        "account_id = 'account-1' AND namespace_kind = 'mailbox' "
        "AND namespace_id = 'mailbox-inbox';"), ==, 3);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uidvalidity FROM mailbox_uid_state WHERE "
        "account_id = 'account-1' AND namespace_kind = 'mailbox' "
        "AND namespace_id = 'mailbox-inbox';"), ==, 1);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uid FROM mailbox_memberships WHERE "
        "membership_id = 'mailbox:mailbox-inbox:journal:11:1';"), ==, 1);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uid FROM mailbox_memberships WHERE "
        "membership_id = 'mailbox:mailbox-inbox:journal:22:2';"), ==, 2);
    assert_query_string (duckdb.connection,
        "SELECT subject FROM message_headers WHERE "
        "message_id = 'journal:11:1';", "First subject");
    assert_query_string (duckdb.connection,
        "SELECT from_addr FROM message_headers WHERE "
        "message_id = 'journal:11:1';", "sender@example.test");
    assert_query_string (duckdb.connection,
        "SELECT to_addr FROM message_headers WHERE "
        "message_id = 'journal:11:1';", "to@example.test");
    assert_query_string (duckdb.connection,
        "SELECT cc_addr FROM message_headers WHERE "
        "message_id = 'journal:11:1';", "cc@example.test");
    assert_query_string (duckdb.connection,
        "SELECT bcc_addr FROM message_headers WHERE "
        "message_id = 'journal:11:1';", "bcc@example.test");
    assert_query_string (duckdb.connection,
        "SELECT date_raw FROM message_headers WHERE "
        "message_id = 'journal:11:1';", "Fri, 12 Jun 2026 10:00:00 +0000");
    assert_query_string (duckdb.connection,
        "SELECT rfc_message_id FROM message_headers WHERE "
        "message_id = 'journal:11:1';", "<first@example.test>");
    g_assert_true (query_is_null (duckdb.connection,
        "SELECT rfc_message_id FROM message_headers WHERE "
        "message_id = 'journal:22:2';"));
    g_assert_true (query_is_null (duckdb.connection,
        "SELECT cc_addr FROM message_headers WHERE "
        "message_id = 'journal:22:2';"));
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT duplicate_message_id_count FROM message_headers WHERE "
        "message_id = 'journal:22:2';"), ==, 2);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT journal_offset FROM message_headers WHERE "
        "message_id = 'journal:22:2';"), ==, 22);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT journal_sequence FROM message_headers WHERE "
        "message_id = 'journal:22:2';"), ==, 2);

    first_message_id = query_string (duckdb.connection,
            "SELECT message_id FROM messages WHERE journal_offset = 11 "
            "AND journal_sequence = 1;");
    first_membership_id = query_string (duckdb.connection,
            "SELECT membership_id FROM mailbox_memberships WHERE "
            "journal_offset = 11 AND journal_sequence = 1;");
    g_assert_cmpstr (first_message_id, ==, "journal:11:1");
    g_assert_cmpstr (first_membership_id, ==,
        "mailbox:mailbox-inbox:journal:11:1");
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_sender_domain_is_materialized_from_from_addr (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record_with_headers (&projection, "sha256:first",
        101, 1001, 11, 1, "<first@example.test>", 0, "First subject",
        "Sender <SENDER@Example.TEST>", "to@example.test", NULL, NULL,
        "Fri, 12 Jun 2026 10:00:00 +0000");
    append_projection_record_with_headers (&projection, "sha256:second",
        202, 1002, 22, 2, "<second@example.test>", 0, "Malformed sender",
        "no-domain-address", "to@example.test", NULL, NULL,
        "Fri, 12 Jun 2026 10:01:00 +0000");
    append_projection_record (&projection, "sha256:third", 303, 1003, 33, 3);

    apply_projection_to_inbox (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    assert_query_string (duckdb.connection,
        "SELECT sender_domain FROM message_headers WHERE "
        "message_id = 'journal:11:1';", "example.test");
    g_assert_true (query_is_null (duckdb.connection,
        "SELECT sender_domain FROM message_headers WHERE "
        "message_id = 'journal:22:2';"));
    g_assert_true (query_is_null (duckdb.connection,
        "SELECT sender_domain FROM message_headers WHERE "
        "message_id = 'journal:33:3';"));
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_header_spans_are_materialized (void)
{
    const gchar *fixture_dir = g_getenv ("WYREBOX_EML_FIXTURE_DIR");
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    g_autoptr (GBytes) input = NULL;
    TestDuckdbFixture duckdb = { 0 };
    gsize input_size = 0;
    const char *input_data = NULL;
    const char *message_id = NULL;
    const char *subject = NULL;
    guint64 message_id_span_start = 0;
    guint64 message_id_span_end = 0;
    guint64 subject_span_start = 0;
    guint64 subject_span_end = 0;

    g_assert_nonnull (fixture_dir);
    input = load_fixture_bytes (fixture_dir, "simple-crlf.eml");
    input_data = g_bytes_get_data (input, &input_size);
    message_id = g_strstr_len (input_data, input_size,
            "Message-ID: <simple-crlf@example.test>\r\n");
    g_assert_nonnull (message_id);
    subject = g_strstr_len (input_data, input_size,
            "Subject: CRLF fixture\r\n");
    g_assert_nonnull (subject);
    message_id_span_start = (guint64)(message_id - input_data);
    message_id_span_end = message_id_span_start +
        (guint64)strlen ("Message-ID: <simple-crlf@example.test>");
    subject_span_start = (guint64)(subject - input_data);
    subject_span_end = subject_span_start +
        (guint64)strlen ("Subject: CRLF fixture");

    append_projection_record_with_headers_and_spans (&projection,
        "sha256:first", 101, 1001, 11, 1, "<first@example.test>", 0,
        "First subject", "Sender <sender@example.test>", "to@example.test",
        NULL, NULL, "Fri, 12 Jun 2026 10:00:00 +0000", TRUE,
        message_id_span_start, message_id_span_end, TRUE, subject_span_start,
        subject_span_end);
    append_projection_record_with_headers (&projection, "sha256:second", 202,
        1002, 22, 2, "<second@example.test>", 0, "Second subject",
        "Sender <sender@example.test>", "to@example.test", NULL, NULL,
        "Fri, 12 Jun 2026 10:01:00 +0000");

    apply_projection_to_inbox (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT message_id_span_start FROM message_headers WHERE "
        "message_id = 'journal:11:1';"), ==, message_id_span_start);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT message_id_span_end FROM message_headers WHERE "
        "message_id = 'journal:11:1';"), ==, message_id_span_end);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT subject_span_start FROM message_headers WHERE "
        "message_id = 'journal:11:1';"), ==, subject_span_start);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT subject_span_end FROM message_headers WHERE "
        "message_id = 'journal:11:1';"), ==, subject_span_end);
    g_assert_true (query_is_null (duckdb.connection,
        "SELECT message_id_span_start FROM message_headers WHERE "
        "message_id = 'journal:22:2';"));
    g_assert_true (query_is_null (duckdb.connection,
        "SELECT subject_span_start FROM message_headers WHERE "
        "message_id = 'journal:22:2';"));
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_duplicate_object_materializes_distinct_messages (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:shared", 101, 1001, 11, 1);
    append_projection_record (&projection, "sha256:shared", 101, 1002, 22, 2);

    apply_projection_to_inbox (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "objects", 1);
    assert_table_count (duckdb.connection, "messages", 2);
    assert_table_count (duckdb.connection, "message_headers", 2);
    assert_table_count (duckdb.connection, "mailbox_memberships", 2);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uid FROM mailbox_memberships WHERE message_id = "
        "'journal:11:1';"), ==, 1);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uid FROM mailbox_memberships WHERE message_id = "
        "'journal:22:2';"), ==, 2);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_date_unix_us_is_materialized_from_rfc5322_date (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record_with_headers (&projection, "sha256:first",
        101, 1001, 11, 1, "<first@example.test>", 0, "First subject",
        "sender@example.test", "to@example.test", NULL, NULL,
        "Fri, 12 Jun 2026 05:00:00 -0500");
    append_projection_record_with_headers (&projection, "sha256:second",
        202, 1002, 22, 2, "<second@example.test>", 0, "Second subject",
        "sender@example.test", "to@example.test", NULL, NULL,
        "12 Jun 2026 19:30 +0930");
    append_projection_record_with_headers (&projection, "sha256:third",
        303, 1003, 33, 3, "<third@example.test>", 0, "Third subject",
        "sender@example.test", "to@example.test", NULL, NULL,
        "Fri, 12 Jun 126 05:00:00 -0500");

    apply_projection_to_inbox (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT date_unix_us FROM message_headers WHERE "
        "message_id = 'journal:11:1';"), ==, 1781258400000000);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT date_unix_us FROM message_headers WHERE "
        "message_id = 'journal:22:2';"), ==, 1781258400000000);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT date_unix_us FROM message_headers WHERE "
        "message_id = 'journal:33:3';"), ==, 1781258400000000);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_missing_and_malformed_dates_materialize_null (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record_with_headers (&projection, "sha256:first",
        101, 1001, 11, 1, "<first@example.test>", 0, "First subject",
        "sender@example.test", "to@example.test", NULL, NULL, NULL);
    append_projection_record_with_headers (&projection, "sha256:second",
        202, 1002, 22, 2, "<second@example.test>", 0, "Second subject",
        "sender@example.test", "to@example.test", NULL, NULL,
        "Fri, 12 Jun 2026 10:00:00 EST");
    append_projection_record_with_headers (&projection, "sha256:third",
        303, 1003, 33, 3, "<third@example.test>", 0, "Third subject",
        "sender@example.test", "to@example.test", NULL, NULL,
        "Thu, 12 Jun 2026 05:00:00 -0500");
    append_projection_record_with_headers (&projection, "sha256:fourth",
        404, 1004, 44, 4, "<fourth@example.test>", 0, "Fourth subject",
        "sender@example.test", "to@example.test", NULL, NULL,
        "Bogus, 12 Jun 2026 05:00:00 -0500");

    apply_projection_to_inbox (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    g_assert_true (query_is_null (duckdb.connection,
        "SELECT date_unix_us FROM message_headers WHERE "
        "message_id = 'journal:11:1';"));
    g_assert_true (query_is_null (duckdb.connection,
        "SELECT date_unix_us FROM message_headers WHERE "
        "message_id = 'journal:22:2';"));
    g_assert_true (query_is_null (duckdb.connection,
        "SELECT date_unix_us FROM message_headers WHERE "
        "message_id = 'journal:33:3';"));
    g_assert_true (query_is_null (duckdb.connection,
        "SELECT date_unix_us FROM message_headers WHERE "
        "message_id = 'journal:44:4';"));
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_reapply_projection_with_date_is_idempotent (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record_with_headers (&projection, "sha256:first",
        101, 1001, 11, 1, "<first@example.test>", 0, "First subject",
        "sender@example.test", "to@example.test", NULL, NULL,
        "Fri, 12 Jun 2026 10:00:00 UTC");

    apply_projection_to_inbox (path, &projection);
    apply_projection_to_inbox (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "message_headers", 1);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT date_unix_us FROM message_headers WHERE "
        "message_id = 'journal:11:1';"), ==, 1781258400000000);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_divergent_message_header_date_conflicts (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) initial = { 0 };
    g_auto (WyreboxDeliveryProjectionList) changed = { 0 };

    append_projection_record_with_headers (&initial, "sha256:first",
        101, 1001, 11, 1, "<first@example.test>", 0, "First subject",
        "sender@example.test", "to@example.test", NULL, NULL,
        "Fri, 12 Jun 2026 10:00:00 +0000");
    append_projection_record_with_headers (&changed, "sha256:first",
        101, 1001, 11, 1, "<first@example.test>", 0, "First subject",
        "sender@example.test", "to@example.test", NULL, NULL,
        "Fri, 12 Jun 2026 11:00:00 +0000");

    apply_projection_to_inbox (path, &initial);
    assert_apply_to_inbox_fails_invalid_data (path, &changed);

    remove_catalog (path);
}

static void
test_shares_instance_with_open_catalog_handle (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);
    append_projection_record (&projection, "sha256:second", 202, 1002, 22, 2);

    g_assert_true (wyrebox_duckdb_open_shared (path, &duckdb.database,
        &error));
    g_assert_no_error (error);
    g_assert_cmpint (duckdb_connect (duckdb.database, &duckdb.connection), ==,
        DuckDBSuccess);
    assert_table_count (duckdb.connection, "mailbox_memberships", 0);

    materializer = wyrebox_delivery_materializer_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_delivery_materializer_apply_to_mailbox (materializer,
        "account-1", "mailbox-inbox", "INBOX", &projection, &error));
    g_assert_no_error (error);

    assert_table_count (duckdb.connection, "mailbox_memberships", 2);
    g_clear_object (&materializer);
    assert_table_count (duckdb.connection, "mailbox_memberships", 2);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
apply_projection_to_account_inbox (const gchar *path, const gchar *account_id,
    const WyreboxDeliveryProjectionList *projection)
{
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;

    materializer = wyrebox_delivery_materializer_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_delivery_materializer_apply_to_inbox (materializer,
        account_id, projection, &error));
    g_assert_no_error (error);
}

static void
test_apply_to_inbox_creates_account_inbox (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) first = { 0 };
    g_auto (WyreboxDeliveryProjectionList) second = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&first, "sha256:first", 101, 1001, 11, 1);
    append_projection_record (&second, "sha256:second", 202, 1002, 22, 2);

    apply_projection_to_account_inbox (path, "account-a", &first);
    apply_projection_to_account_inbox (path, "account-b", &second);

    open_duckdb_fixture (path, &duckdb);
    assert_query_string (duckdb.connection,
        "SELECT imap_name FROM mailboxes WHERE mailbox_id = 'inbox:account-a' "
        "AND account_id = 'account-a';", "INBOX");
    assert_query_string (duckdb.connection,
        "SELECT imap_name FROM mailboxes WHERE mailbox_id = 'inbox:account-b' "
        "AND account_id = 'account-b';", "INBOX");
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uid FROM mailbox_memberships WHERE "
        "membership_id = 'mailbox:inbox:account-a:journal:11:1';"), ==, 1);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uid FROM mailbox_memberships WHERE "
        "membership_id = 'mailbox:inbox:account-b:journal:22:2';"), ==, 1);
    assert_materialization_checkpoint (duckdb.connection, 22, 2);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_apply_to_inbox_reuses_existing_inbox_row (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "INSERT INTO accounts (account_id) VALUES ('account-1');");
    execute_sql (duckdb.connection,
        "INSERT INTO mailboxes ("
        "mailbox_id, account_id, imap_name, is_selectable, is_visible"
        ") VALUES ('mailbox-inbox', 'account-1', 'INBOX', TRUE, TRUE);");
    close_duckdb_fixture (&duckdb);

    apply_projection_to_account_inbox (path, "account-1", &projection);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "mailboxes", 1);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uid FROM mailbox_memberships WHERE "
        "membership_id = 'mailbox:mailbox-inbox:journal:11:1';"), ==, 1);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
seed_account_mailboxes (const gchar *path, const gchar *values)
{
    TestDuckdbFixture duckdb = { 0 };
    g_autofree gchar *sql = g_strconcat ("INSERT INTO mailboxes ("
            "mailbox_id, account_id, imap_name, is_selectable, is_visible"
            ") VALUES ", values, ";", NULL);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "INSERT INTO accounts (account_id) VALUES ('account-1');");
    execute_sql (duckdb.connection, sql);
    close_duckdb_fixture (&duckdb);
}

/* IMAP INBOX is case-insensitive (#323): reuse the row, keep its name. */
static void
test_apply_to_inbox_reuses_inbox_row_of_any_case (void)
{
    const gchar *const names[] = { "Inbox", "inbox", "iNbOx" };

    for (gsize i = 0; i < G_N_ELEMENTS (names); i++) {
        g_autofree gchar *path = create_bootstrap_catalog ();
        g_autofree gchar *values = g_strdup_printf ("('mailbox-inbox', "
                "'account-1', '%s', TRUE, TRUE)", names[i]);
        g_autofree gchar *materializer_id = NULL;
        g_autoptr (GError) error = NULL;
        g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;
        g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
        TestDuckdbFixture duckdb = { 0 };

        append_projection_record (&projection, "sha256:first", 101, 1001, 11,
            1);
        seed_account_mailboxes (path, values);

        materializer = wyrebox_delivery_materializer_new_duckdb (path, &error);
        g_assert_no_error (error);
        g_assert_true (wyrebox_delivery_materializer_resolve_inbox_id (
                materializer, "account-1", &materializer_id, &error));
        g_assert_no_error (error);
        g_assert_cmpstr (materializer_id, ==, "mailbox-inbox");
        g_clear_object (&materializer);

        apply_projection_to_account_inbox (path, "account-1", &projection);

        open_duckdb_fixture (path, &duckdb);
        assert_table_count (duckdb.connection, "mailboxes", 1);
        assert_query_string (duckdb.connection,
            "SELECT imap_name FROM mailboxes WHERE "
            "mailbox_id = 'mailbox-inbox';", names[i]);
        g_assert_cmpuint (query_uint64 (duckdb.connection,
            "SELECT uid FROM mailbox_memberships WHERE "
            "membership_id = 'mailbox:mailbox-inbox:journal:11:1';"), ==, 1);
        close_duckdb_fixture (&duckdb);
        remove_catalog (path);
    }
}

/*
 * As for SELECT, a row named exactly INBOX wins over its case variants, so an
 * account that already has both keeps delivering where IMAP reads.
 */
static void
test_apply_to_inbox_prefers_exact_inbox_row (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);
    seed_account_mailboxes (path,
        "('mailbox-legacy', 'account-1', 'Inbox', TRUE, TRUE),"
        "('mailbox-lower', 'account-1', 'inbox', TRUE, TRUE),"
        "('mailbox-z', 'account-1', 'INBOX', TRUE, TRUE)");

    apply_projection_to_account_inbox (path, "account-1", &projection);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "mailboxes", 3);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uid FROM mailbox_memberships WHERE "
        "membership_id = 'mailbox:mailbox-z:journal:11:1';"), ==, 1);
    assert_table_count (duckdb.connection, "mailbox_memberships", 1);
    close_duckdb_fixture (&duckdb);
    remove_catalog (path);
}

/*
 * Several rows whose names differ from INBOX only in ASCII case, and none
 * named exactly INBOX, leave no single INBOX: delivery fails as invalid
 * data, naming every row, and changes nothing.
 */
static void
test_apply_to_inbox_rejects_inbox_case_variants (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);
    seed_account_mailboxes (path,
        "('mailbox-lower', 'account-1', 'inbox', TRUE, TRUE),"
        "('mailbox-legacy', 'account-1', 'Inbox', TRUE, TRUE)");

    materializer = wyrebox_delivery_materializer_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_false (wyrebox_delivery_materializer_apply_to_inbox (materializer,
        "account-1", &projection, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_assert_nonnull (strstr (error->message, "account-1"));
    g_assert_nonnull (strstr (error->message, "differ only in case"));
    g_assert_nonnull (strstr (error->message, "mailbox-legacy (Inbox)"));
    g_assert_nonnull (strstr (error->message, "mailbox-lower (inbox)"));
    g_clear_object (&materializer);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "mailboxes", 2);
    assert_table_count (duckdb.connection, "mailbox_memberships", 0);
    assert_table_count (duckdb.connection, "mailbox_uid_state", 0);
    close_duckdb_fixture (&duckdb);
    remove_catalog (path);
}

/*
 * Only ASCII case is ignored. DuckDB lower() folds U+0130 to 'i', so the
 * dotted capital I must not make a lookalike count as INBOX.
 */
static void
test_resolve_inbox_id_ignores_non_ascii_lookalikes (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_autofree gchar *mailbox_id = NULL;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;

    seed_account_mailboxes (path,
        "('mailbox-dotted', 'account-1', '\xc4\xb0NBOX', TRUE, TRUE),"
        "('mailbox-dotless', 'account-1', '\xc4\xb1nbox', TRUE, TRUE)");

    materializer = wyrebox_delivery_materializer_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_delivery_materializer_resolve_inbox_id (
            materializer, "account-1", &mailbox_id, &error));
    g_assert_no_error (error);
    g_assert_cmpstr (mailbox_id, ==, "inbox:account-1");
    g_clear_object (&materializer);
    remove_catalog (path);
}

static void
test_reapply_projection_is_idempotent (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);
    append_projection_record (&projection, "sha256:second", 202, 1002, 22, 2);

    apply_projection_to_inbox (path, &projection);
    apply_projection_to_inbox (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "INSERT INTO message_flags ("
        "membership_id, account_id, mailbox_id, flag_name, "
        "journal_offset, journal_sequence"
        ") VALUES ("
        "'mailbox:mailbox-inbox:journal:11:1', "
        "'account-1', 'mailbox-inbox', '\\Seen', 100, 1" ");");
    execute_sql (duckdb.connection,
        "INSERT INTO message_keywords ("
        "membership_id, account_id, mailbox_id, keyword_name, "
        "journal_offset, journal_sequence"
        ") VALUES ("
        "'mailbox:mailbox-inbox:journal:11:1', "
        "'account-1', 'mailbox-inbox', 'todo', 101, 1" ");");
    close_duckdb_fixture (&duckdb);

    apply_projection_to_inbox (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "accounts", 1);
    assert_table_count (duckdb.connection, "mailboxes", 1);
    assert_table_count (duckdb.connection, "mailbox_uid_state", 1);
    assert_table_count (duckdb.connection, "objects", 2);
    assert_table_count (duckdb.connection, "messages", 2);
    assert_table_count (duckdb.connection, "message_headers", 2);
    assert_table_count (duckdb.connection, "mailbox_memberships", 2);
    assert_table_count (duckdb.connection, "message_flags", 1);
    assert_table_count (duckdb.connection, "message_keywords", 1);
    assert_materialization_checkpoint (duckdb.connection, 22, 2);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uidnext FROM mailbox_uid_state WHERE "
        "account_id = 'account-1' AND namespace_kind = 'mailbox' "
        "AND namespace_id = 'mailbox-inbox';"), ==, 3);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT journal_offset FROM message_flags WHERE "
        "membership_id = 'mailbox:mailbox-inbox:journal:11:1' "
        "AND flag_name = '\\Seen';"), ==, 100);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT journal_offset FROM message_keywords WHERE "
        "membership_id = 'mailbox:mailbox-inbox:journal:11:1' "
        "AND keyword_name = 'todo';"), ==, 101);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_duplicate_object_allows_membership_scoped_attributes (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:shared", 101, 1001, 11, 1);
    append_projection_record (&projection, "sha256:shared", 101, 1002, 22, 2);

    apply_projection_to_inbox (path, &projection);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "INSERT INTO message_flags ("
        "membership_id, account_id, mailbox_id, flag_name, "
        "journal_offset, journal_sequence"
        ") VALUES ("
        "'mailbox:mailbox-inbox:journal:11:1', "
        "'account-1', 'mailbox-inbox', '\\Seen', 100, 1" ");");
    execute_sql (duckdb.connection,
        "INSERT INTO message_flags ("
        "membership_id, account_id, mailbox_id, flag_name, "
        "journal_offset, journal_sequence"
        ") VALUES ("
        "'mailbox:mailbox-inbox:journal:22:2', "
        "'account-1', 'mailbox-inbox', '\\Answered', 101, 1" ");");
    execute_sql (duckdb.connection,
        "INSERT INTO message_keywords ("
        "membership_id, account_id, mailbox_id, keyword_name, "
        "journal_offset, journal_sequence"
        ") VALUES ("
        "'mailbox:mailbox-inbox:journal:11:1', "
        "'account-1', 'mailbox-inbox', 'todo', 200, 1" ");");
    execute_sql (duckdb.connection,
        "INSERT INTO message_keywords ("
        "membership_id, account_id, mailbox_id, keyword_name, "
        "journal_offset, journal_sequence"
        ") VALUES ("
        "'mailbox:mailbox-inbox:journal:22:2', "
        "'account-1', 'mailbox-inbox', 'later', 201, 1" ");");

    assert_table_count (duckdb.connection, "objects", 1);
    assert_table_count (duckdb.connection, "messages", 2);
    assert_table_count (duckdb.connection, "mailbox_memberships", 2);
    assert_table_count (duckdb.connection, "message_flags", 2);
    assert_table_count (duckdb.connection, "message_keywords", 2);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT COUNT(DISTINCT object_id) FROM messages;"), ==, 1);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT COUNT(*) FROM message_flags WHERE "
        "membership_id = 'mailbox:mailbox-inbox:journal:11:1' "
        "AND flag_name = '\\Seen';"), ==, 1);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT COUNT(*) FROM message_flags WHERE "
        "membership_id = 'mailbox:mailbox-inbox:journal:22:2' "
        "AND flag_name = '\\Answered';"), ==, 1);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT COUNT(*) FROM message_keywords WHERE "
        "membership_id = 'mailbox:mailbox-inbox:journal:11:1' "
        "AND keyword_name = 'todo';"), ==, 1);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT COUNT(*) FROM message_keywords WHERE "
        "membership_id = 'mailbox:mailbox-inbox:journal:22:2' "
        "AND keyword_name = 'later';"), ==, 1);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_suffix_overlap_apply_preserves_existing_uids (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) initial = { 0 };
    g_auto (WyreboxDeliveryProjectionList) suffix = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&initial, "sha256:first", 101, 1001, 11, 1);
    append_projection_record (&initial, "sha256:second", 202, 1002, 22, 2);
    append_projection_record (&suffix, "sha256:second", 202, 1002, 22, 2);
    append_projection_record (&suffix, "sha256:third", 303, 1003, 33, 3);

    apply_projection_to_inbox (path, &initial);
    apply_projection_to_inbox (path, &suffix);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "objects", 3);
    assert_table_count (duckdb.connection, "messages", 3);
    assert_table_count (duckdb.connection, "message_headers", 3);
    assert_table_count (duckdb.connection, "mailbox_memberships", 3);
    assert_materialization_checkpoint (duckdb.connection, 33, 3);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uid FROM mailbox_memberships WHERE message_id = "
        "'journal:22:2';"), ==, 2);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uid FROM mailbox_memberships WHERE message_id = "
        "'journal:33:3';"), ==, 3);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uidnext FROM mailbox_uid_state WHERE "
        "account_id = 'account-1' AND namespace_kind = 'mailbox' "
        "AND namespace_id = 'mailbox-inbox';"), ==, 4);
    close_duckdb_fixture (&duckdb);

    apply_projection_to_inbox (path, &suffix);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "objects", 3);
    assert_table_count (duckdb.connection, "messages", 3);
    assert_table_count (duckdb.connection, "message_headers", 3);
    assert_table_count (duckdb.connection, "mailbox_memberships", 3);
    assert_materialization_checkpoint (duckdb.connection, 33, 3);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uidnext FROM mailbox_uid_state WHERE "
        "account_id = 'account-1' AND namespace_kind = 'mailbox' "
        "AND namespace_id = 'mailbox-inbox';"), ==, 4);
    close_duckdb_fixture (&duckdb);

    apply_projection_to_inbox (path, &initial);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "objects", 3);
    assert_table_count (duckdb.connection, "messages", 3);
    assert_table_count (duckdb.connection, "message_headers", 3);
    assert_table_count (duckdb.connection, "mailbox_memberships", 3);
    assert_materialization_checkpoint (duckdb.connection, 33, 3);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uidnext FROM mailbox_uid_state WHERE "
        "account_id = 'account-1' AND namespace_kind = 'mailbox' "
        "AND namespace_id = 'mailbox-inbox';"), ==, 4);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_later_record_failure_rolls_back_apply (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);
    append_projection_record (&projection, NULL, 202, 1002, 22, 2);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "INSERT INTO materialization_checkpoint ("
        "checkpoint_key, journal_offset, journal_sequence"
        ") VALUES ('materialization', 99, 9);");
    close_duckdb_fixture (&duckdb);

    materializer = wyrebox_delivery_materializer_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (materializer);
    g_assert_false (wyrebox_delivery_materializer_apply_to_mailbox (
            materializer,
            "account-1", "mailbox-inbox", "INBOX", &projection, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "accounts", 0);
    assert_table_count (duckdb.connection, "mailboxes", 0);
    assert_table_count (duckdb.connection, "mailbox_uid_state", 0);
    assert_table_count (duckdb.connection, "objects", 0);
    assert_table_count (duckdb.connection, "messages", 0);
    assert_table_count (duckdb.connection, "mailbox_memberships", 0);
    assert_materialization_checkpoint (duckdb.connection, 99, 9);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_apply_to_inbox_without_checkpoint_keeps_checkpoint (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);
    append_projection_record (&projection, "sha256:second", 202, 1002, 22, 2);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "INSERT INTO materialization_checkpoint ("
        "checkpoint_key, journal_offset, journal_sequence"
        ") VALUES ('materialization', 5, 1);");
    close_duckdb_fixture (&duckdb);

    materializer = wyrebox_delivery_materializer_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_delivery_materializer_apply_to_inbox_full (
            materializer, "account-1", &projection, FALSE, &error));
    g_assert_no_error (error);
    g_clear_object (&materializer);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "mailbox_memberships", 2);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT uidnext FROM mailbox_uid_state WHERE "
        "account_id = 'account-1' AND namespace_id = 'inbox:account-1';"), ==,
        3);
    assert_materialization_checkpoint (duckdb.connection, 5, 1);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_apply_to_inbox_constraint_violation_is_invalid_data (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);

    /*
     * A membership owned by another account occupies UID 1 of the INBOX that
     * will be created for account-a, so inserting account-a's first membership
     * violates UNIQUE(mailbox_id, uid).
     */
    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "INSERT INTO mailbox_memberships ("
        "membership_id, account_id, mailbox_id, message_id, uid, "
        "internal_date_unix_us, journal_offset, journal_sequence, is_visible"
        ") VALUES ('foreign', 'account-x', 'inbox:account-a', 'journal:5:1', "
        "1, 1000, 5, 1, TRUE);");
    close_duckdb_fixture (&duckdb);

    materializer = wyrebox_delivery_materializer_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_false (wyrebox_delivery_materializer_apply_to_inbox (materializer,
        "account-a", &projection, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_assert_nonnull (strstr (error->message, "Constraint Error"));
    g_clear_object (&materializer);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "accounts", 0);
    assert_table_count (duckdb.connection, "mailboxes", 0);
    assert_table_count (duckdb.connection, "messages", 0);
    assert_table_count (duckdb.connection, "mailbox_memberships", 1);
    assert_table_count (duckdb.connection, "materialization_checkpoint", 0);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static char *
flag_state (duckdb_connection connection, const gchar *table,
    const gchar *name_column)
{
    g_autofree gchar *sql = g_strdup_printf ("SELECT COALESCE(string_agg("
            "%s || '@' || journal_offset || ':' || journal_sequence || '/' || "
            "account_id || '/' || mailbox_id, ' ' ORDER BY %s), '') FROM %s "
            "WHERE membership_id = 'mailbox:inbox:account-1:journal:11:1';",
            name_column, name_column, table);

    return query_string (connection, sql);
}

static void
assert_flag_state (const gchar *path, const gchar *expected_flags,
    const gchar *expected_keywords)
{
    TestDuckdbFixture duckdb = { 0 };
    g_autofree gchar *flags = NULL;
    g_autofree gchar *keywords = NULL;

    open_duckdb_fixture (path, &duckdb);
    flags = flag_state (duckdb.connection, "message_flags", "flag_name");
    keywords = flag_state (duckdb.connection, "message_keywords",
            "keyword_name");
    close_duckdb_fixture (&duckdb);

    g_assert_cmpstr (flags, ==, expected_flags);
    g_assert_cmpstr (keywords, ==, expected_keywords);
}

static gchar *
create_catalog_with_one_inbox_message (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);
    apply_projection_to_account_inbox (path, "account-1", &projection);
    return g_steal_pointer (&path);
}

static gboolean
apply_flag_change (const gchar *path, WyreboxFlagChangedMode mode,
    const gchar *flags, const gchar *keywords,
    guint64 uidvalidity, guint64 uid, guint64 journal_offset,
    guint64 journal_sequence, gboolean advance_checkpoint, GError **error)
{
    g_auto (GStrv) system_flags = g_strsplit (flags, " ", -1);
    g_auto (GStrv) user_keywords = g_strsplit (keywords, " ", -1);
    WyreboxFlagChangedPayload payload = {
        .account_id = (char *)"account-1",
        .mailbox_id = (char *)"inbox:account-1",
        .uidvalidity = uidvalidity,
        .uid = uid,
        .mode = mode,
        .system_flags = flags[0] != '\0' ? system_flags : NULL,
        .user_keywords = keywords[0] != '\0' ? user_keywords : NULL,
    };

    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;

    materializer = wyrebox_delivery_materializer_new_duckdb (path, error);
    if (materializer == NULL)
        return FALSE;

    return wyrebox_delivery_materializer_apply_flag_change (materializer,
               &payload, journal_offset, journal_sequence, advance_checkpoint,
               error);
}

static void
apply_flag_change_ok (const gchar *path, WyreboxFlagChangedMode mode,
    const gchar *flags, const gchar *keywords,
    guint64 journal_offset, guint64 journal_sequence)
{
    g_autoptr (GError) error = NULL;

    g_assert_true (apply_flag_change (path, mode, flags, keywords, 1,
        1, journal_offset, journal_sequence, TRUE, &error));
    g_assert_no_error (error);
}

#define FLAG_SUFFIX "/account-1/inbox:account-1"

static void
test_flag_change_keyword_case_keeps_first_spelling (void)
{
    g_autofree gchar *path = create_catalog_with_one_inbox_message ();

    apply_flag_change_ok (path, WYREBOX_FLAG_CHANGED_MODE_SET,
        "", "Todo", 30, 2);
    assert_flag_state (path, "", "Todo@30:2" FLAG_SUFFIX);

    apply_flag_change_ok (path, WYREBOX_FLAG_CHANGED_MODE_SET,
        "", "todo", 40, 3);
    assert_flag_state (path, "", "Todo@30:2" FLAG_SUFFIX);

    apply_flag_change_ok (path, WYREBOX_FLAG_CHANGED_MODE_CLEAR,
        "", "TODO", 50, 4);
    assert_flag_state (path, "", "");

    apply_flag_change_ok (path, WYREBOX_FLAG_CHANGED_MODE_SET,
        "", "Todo", 60, 5);
    apply_flag_change_ok (path, WYREBOX_FLAG_CHANGED_MODE_REPLACE,
        "", "todo", 70, 6);
    assert_flag_state (path, "", "Todo@60:5" FLAG_SUFFIX);

    remove_catalog (path);
}

static void
test_flag_change_set_clear_replace (void)
{
    g_autofree gchar *path = create_catalog_with_one_inbox_message ();
    g_autoptr (GError) error = NULL;
    TestDuckdbFixture duckdb = { 0 };

    apply_flag_change_ok (path, WYREBOX_FLAG_CHANGED_MODE_SET,
        "\\Seen \\Flagged", "project-x", 30, 2);
    assert_flag_state (path,
        "\\Flagged@30:2" FLAG_SUFFIX " \\Seen@30:2" FLAG_SUFFIX,
        "project-x@30:2" FLAG_SUFFIX);

    apply_flag_change_ok (path, WYREBOX_FLAG_CHANGED_MODE_SET,
        "\\Seen \\Answered", "", 40, 3);
    assert_flag_state (path,
        "\\Answered@40:3" FLAG_SUFFIX " \\Flagged@30:2" FLAG_SUFFIX
        " \\Seen@30:2" FLAG_SUFFIX, "project-x@30:2" FLAG_SUFFIX);

    apply_flag_change_ok (path, WYREBOX_FLAG_CHANGED_MODE_CLEAR,
        "\\Flagged \\Draft", "project-x", 50, 4);
    assert_flag_state (path,
        "\\Answered@40:3" FLAG_SUFFIX " \\Seen@30:2" FLAG_SUFFIX, "");

    apply_flag_change_ok (path, WYREBOX_FLAG_CHANGED_MODE_REPLACE,
        "\\Seen \\Draft", "urgent", 60, 5);
    assert_flag_state (path,
        "\\Draft@60:5" FLAG_SUFFIX " \\Seen@30:2" FLAG_SUFFIX,
        "urgent@60:5" FLAG_SUFFIX);

    apply_flag_change_ok (path, WYREBOX_FLAG_CHANGED_MODE_REPLACE,
        "", "", 70, 6);
    assert_flag_state (path, "", "");

    open_duckdb_fixture (path, &duckdb);
    assert_materialization_checkpoint (duckdb.connection, 70, 6);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
apply_flag_change_sequence (const gchar *path, guint first, guint last)
{
    static const struct
    {
        WyreboxFlagChangedMode mode;
        const gchar *flags;
        const gchar *keywords;
    } changes[] = {
        {WYREBOX_FLAG_CHANGED_MODE_SET, "\\Seen", "a b"},
        {WYREBOX_FLAG_CHANGED_MODE_CLEAR, "\\Seen", "a"},
        {WYREBOX_FLAG_CHANGED_MODE_SET, "\\Seen \\Flagged", "a"},
        {WYREBOX_FLAG_CHANGED_MODE_REPLACE, "\\Flagged \\Draft", "b"},
        {WYREBOX_FLAG_CHANGED_MODE_SET, "\\Draft", "c"},
    };

    for (guint i = first; i <= last; i++) {
        apply_flag_change_ok (path, changes[i].mode, changes[i].flags,
            changes[i].keywords, 100 + 10 * i, 10 + i);
    }
}

static void
test_flag_change_suffix_reapply_is_idempotent (void)
{
    g_autofree gchar *path = create_catalog_with_one_inbox_message ();
    g_autoptr (GError) error = NULL;
    TestDuckdbFixture duckdb = { 0 };
    g_autofree gchar *flags = NULL;
    g_autofree gchar *keywords = NULL;

    apply_flag_change_sequence (path, 0, 4);

    open_duckdb_fixture (path, &duckdb);
    flags = flag_state (duckdb.connection, "message_flags", "flag_name");
    keywords = flag_state (duckdb.connection, "message_keywords",
            "keyword_name");
    close_duckdb_fixture (&duckdb);
    g_assert_cmpstr (flags, ==,
        "\\Draft@130:13" FLAG_SUFFIX " \\Flagged@120:12" FLAG_SUFFIX);
    g_assert_cmpstr (keywords, ==,
        "b@100:10" FLAG_SUFFIX " c@140:14" FLAG_SUFFIX);

    for (guint first = 0; first <= 4; first++) {
        apply_flag_change_sequence (path, first, 4);
        assert_flag_state (path, flags, keywords);
    }

    remove_catalog (path);
}

static void
test_flag_change_unknown_target_is_invalid_data (void)
{
    g_autofree gchar *path = create_catalog_with_one_inbox_message ();
    g_autoptr (GError) error = NULL;
    TestDuckdbFixture duckdb = { 0 };

    g_assert_false (apply_flag_change (path,
        WYREBOX_FLAG_CHANGED_MODE_SET, "\\Seen", "", 1, 2, 30, 2, TRUE,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error (&error);

    g_assert_false (apply_flag_change (path,
        WYREBOX_FLAG_CHANGED_MODE_SET, "\\Seen", "", 2, 1, 30, 2, TRUE,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "message_flags", 0);
    assert_materialization_checkpoint (duckdb.connection, 11, 1);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_flag_change_without_checkpoint_keeps_checkpoint (void)
{
    g_autofree gchar *path = create_catalog_with_one_inbox_message ();
    g_autoptr (GError) error = NULL;
    TestDuckdbFixture duckdb = { 0 };

    g_assert_true (apply_flag_change (path,
        WYREBOX_FLAG_CHANGED_MODE_SET, "\\Seen", "", 1, 1, 30, 2, FALSE,
        &error));
    g_assert_no_error (error);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "message_flags", 1);
    assert_materialization_checkpoint (duckdb.connection, 11, 1);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static gboolean
apply_memberships_expunged (const gchar *path, guint64 *uids, gsize n_uids,
    guint64 uidvalidity, guint64 journal_offset, guint64 journal_sequence,
    gboolean advance_checkpoint, GError **error)
{
    WyreboxMembershipsExpungedPayload payload = {
        .account_id = (char *)"account-1",
        .mailbox_id = (char *)"inbox:account-1",
        .uidvalidity = uidvalidity,
        .uids = uids,
        .n_uids = n_uids,
    };
    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;

    materializer = wyrebox_delivery_materializer_new_duckdb (path, error);
    if (materializer == NULL)
        return FALSE;

    return wyrebox_delivery_materializer_apply_memberships_expunged (
        materializer, &payload, journal_offset, journal_sequence,
        advance_checkpoint, error);
}

static void
assert_membership_visibility (const gchar *path, guint64 uid,
    gboolean expected_visible, guint64 expected_expunged_offset,
    guint64 expected_expunged_sequence)
{
    TestDuckdbFixture duckdb = { 0 };
    g_autofree gchar *visible_sql = NULL;
    g_autofree gchar *offset_sql = NULL;
    g_autofree gchar *sequence_sql = NULL;

    open_duckdb_fixture (path, &duckdb);
    visible_sql = g_strdup_printf (
        "SELECT CAST(is_visible AS UBIGINT) FROM mailbox_memberships "
        "WHERE mailbox_id = 'inbox:account-1' AND uid = %"
        G_GUINT64_FORMAT ";", uid);
    offset_sql = g_strdup_printf (
        "SELECT COALESCE(expunged_journal_offset, 0) FROM "
        "mailbox_memberships WHERE mailbox_id = 'inbox:account-1' AND "
        "uid = %" G_GUINT64_FORMAT ";", uid);
    sequence_sql = g_strdup_printf (
        "SELECT COALESCE(expunged_journal_sequence, 0) FROM "
        "mailbox_memberships WHERE mailbox_id = 'inbox:account-1' AND "
        "uid = %" G_GUINT64_FORMAT ";", uid);
    g_assert_cmpuint (query_uint64 (duckdb.connection, visible_sql), ==,
        expected_visible ? 1 : 0);
    g_assert_cmpuint (query_uint64 (duckdb.connection, offset_sql), ==,
        expected_expunged_offset);
    g_assert_cmpuint (query_uint64 (duckdb.connection, sequence_sql), ==,
        expected_expunged_sequence);
    close_duckdb_fixture (&duckdb);
}

static void
test_memberships_expunged_tombs_visible_uids (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    g_autoptr (GError) error = NULL;
    guint64 uids[] = { 1, 2 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);
    append_projection_record (&projection, "sha256:second", 102, 1002, 21, 2);
    apply_projection_to_account_inbox (path, "account-1", &projection);

    g_assert_true (apply_memberships_expunged (path, uids, G_N_ELEMENTS (uids),
        1, 30, 3, TRUE, &error));
    g_assert_no_error (error);

    assert_membership_visibility (path, 1, FALSE, 30, 3);
    assert_membership_visibility (path, 2, FALSE, 30, 3);

    open_duckdb_fixture (path, &duckdb);
    assert_materialization_checkpoint (duckdb.connection, 30, 3);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_memberships_expunged_reapply_same_record_is_noop (void)
{
    g_autofree gchar *path = create_catalog_with_one_inbox_message ();
    g_autoptr (GError) error = NULL;
    guint64 uids[] = { 1 };

    g_assert_true (apply_memberships_expunged (path, uids, 1, 1, 30, 2, TRUE,
        &error));
    g_assert_no_error (error);
    g_assert_true (apply_memberships_expunged (path, uids, 1, 1, 30, 2, TRUE,
        &error));
    g_assert_no_error (error);

    assert_membership_visibility (path, 1, FALSE, 30, 2);
    remove_catalog (path);
}

static void
test_delivery_reapply_after_later_tombstone_is_accepted (void)
{
    g_autofree gchar *path = create_catalog_with_one_inbox_message ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;
    guint64 uids[] = { 1 };
    TestDuckdbFixture duckdb = { 0 };

    g_assert_true (apply_memberships_expunged (path, uids, 1, 1, 30, 2, TRUE,
        &error));
    g_assert_no_error (error);

    /* The delivery at sequence 1 was tombstoned by the later sequence 2. */
    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);
    materializer = wyrebox_delivery_materializer_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_delivery_materializer_apply_to_inbox (materializer,
        "account-1", &projection, &error));
    g_assert_no_error (error);

    assert_membership_visibility (path, 1, FALSE, 30, 2);
    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "mailbox_memberships", 1);
    close_duckdb_fixture (&duckdb);
    remove_catalog (path);
}

static void
test_memberships_expunged_unknown_target_is_invalid_data (void)
{
    g_autofree gchar *path = create_catalog_with_one_inbox_message ();
    g_autoptr (GError) error = NULL;
    guint64 missing_uid[] = { 2 };
    guint64 wrong_uidvalidity[] = { 1 };

    g_assert_false (apply_memberships_expunged (path, missing_uid, 1, 1, 30, 2,
        TRUE, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error (&error);

    g_assert_false (apply_memberships_expunged (path, wrong_uidvalidity, 1, 2,
        30, 2, TRUE, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);

    assert_membership_visibility (path, 1, TRUE, 0, 0);
    remove_catalog (path);
}

static gchar *
create_catalog_with_two_messages_and_archive (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };
    TestDuckdbFixture duckdb = { 0 };

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);
    append_projection_record (&projection, "sha256:second", 102, 1002, 21, 2);
    apply_projection_to_account_inbox (path, "account-1", &projection);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "INSERT INTO mailboxes (mailbox_id, account_id, imap_name, "
        "is_selectable, is_visible) VALUES "
        "('archive:account-1', 'account-1', 'Archive', TRUE, TRUE);");
    close_duckdb_fixture (&duckdb);
    return g_steal_pointer (&path);
}

static char *copy_seen_flags[] = { (char *)"\\Seen", NULL };
static char *copy_keywords[] = { (char *)"project-x", NULL };

static void
fill_copy_items (WyreboxMembershipsCopiedItem items[2])
{
    items[0] = (WyreboxMembershipsCopiedItem) {
        .src_uid = 1,
        .dst_uid = 5,
        .internal_date_unix_us = 7001,
        .message_id = (char *)"journal:11:1",
        .system_flags = copy_seen_flags,
        .user_keywords = copy_keywords,
    };
    items[1] = (WyreboxMembershipsCopiedItem) {
        .src_uid = 2,
        .dst_uid = 6,
        .internal_date_unix_us = 7002,
        .message_id = (char *)"journal:21:2",
    };
}

static WyreboxMembershipsCopiedPayload
copy_payload (WyreboxMembershipsCopiedItem *items, gsize n_items)
{
    return (WyreboxMembershipsCopiedPayload) {
               .account_id = (char *)"account-1",
               .source_mailbox_id = (char *)"inbox:account-1",
               .dest_mailbox_id = (char *)"archive:account-1",
               .source_uidvalidity = 1,
               .dest_uidvalidity = 1,
               .items = items,
               .n_items = n_items,
    };
}

static gboolean
apply_memberships_copied (const gchar *path,
    const WyreboxMembershipsCopiedPayload *payload, gboolean is_move,
    guint64 journal_offset, guint64 journal_sequence, GError **error)
{
    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;

    materializer = wyrebox_delivery_materializer_new_duckdb (path, error);
    if (materializer == NULL)
        return FALSE;

    if (is_move)
        return wyrebox_delivery_materializer_apply_memberships_moved (
            materializer, payload, journal_offset, journal_sequence, TRUE,
            error);

    return wyrebox_delivery_materializer_apply_memberships_copied (
        materializer, payload, journal_offset, journal_sequence, TRUE, error);
}

static void
assert_mailbox_row (const gchar *path, const gchar *mailbox_id, guint64 uid,
    const gchar *expected)
{
    TestDuckdbFixture duckdb = { 0 };
    g_autofree gchar *sql = NULL;

    open_duckdb_fixture (path, &duckdb);
    sql = g_strdup_printf (
        "SELECT membership_id || '|' || message_id || '|' || "
        "CAST(internal_date_unix_us AS VARCHAR) || '|' || "
        "CAST(journal_offset AS VARCHAR) || ':' || "
        "CAST(journal_sequence AS VARCHAR) || ':' || "
        "CAST(journal_item AS VARCHAR) || '|' || "
        "CAST(is_visible AS VARCHAR) FROM mailbox_memberships "
        "WHERE mailbox_id = '%s' AND uid = %" G_GUINT64_FORMAT ";",
        mailbox_id, uid);
    assert_query_string (duckdb.connection, sql, expected);
    close_duckdb_fixture (&duckdb);
}

static void
assert_archive_state (const gchar *path, guint64 n_memberships,
    guint64 n_flags, guint64 n_keywords, guint64 uidnext)
{
    TestDuckdbFixture duckdb = { 0 };
    g_autofree gchar *sql = NULL;

    open_duckdb_fixture (path, &duckdb);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT COUNT(*) FROM mailbox_memberships "
        "WHERE mailbox_id = 'archive:account-1';"), ==, n_memberships);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT COUNT(*) FROM message_flags "
        "WHERE mailbox_id = 'archive:account-1';"), ==, n_flags);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT COUNT(*) FROM message_keywords "
        "WHERE mailbox_id = 'archive:account-1';"), ==, n_keywords);
    if (uidnext != 0) {
        sql = g_strdup_printf (
            "SELECT COUNT(*) FROM mailbox_uid_state WHERE "
            "namespace_kind = 'mailbox' AND "
            "namespace_id = 'archive:account-1' AND uidnext = %"
            G_GUINT64_FORMAT " AND uidvalidity = 1;", uidnext);
        g_assert_cmpuint (query_uint64 (duckdb.connection, sql), ==, 1);
    }
    close_duckdb_fixture (&duckdb);
}

#define ARCHIVE_ROW_5 \
        "mailbox:archive:account-1:journal:30:3:0|journal:11:1|7001|30:3:0|true"
#define ARCHIVE_ROW_6 \
        "mailbox:archive:account-1:journal:30:3:1|journal:21:2|7002|30:3:1|true"

static void
test_memberships_copied_adds_destination_rows (void)
{
    g_autofree gchar *path = create_catalog_with_two_messages_and_archive ();
    g_autoptr (GError) error = NULL;
    WyreboxMembershipsCopiedItem items[2];
    WyreboxMembershipsCopiedPayload payload;
    TestDuckdbFixture duckdb = { 0 };

    fill_copy_items (items);
    payload = copy_payload (items, G_N_ELEMENTS (items));

    g_assert_true (apply_memberships_copied (path, &payload, FALSE, 30, 3,
        &error));
    g_assert_no_error (error);

    assert_mailbox_row (path, "archive:account-1", 5, ARCHIVE_ROW_5);
    assert_mailbox_row (path, "archive:account-1", 6, ARCHIVE_ROW_6);
    assert_archive_state (path, 2, 1, 1, 7);
    assert_membership_visibility (path, 1, TRUE, 0, 0);
    assert_membership_visibility (path, 2, TRUE, 0, 0);

    open_duckdb_fixture (path, &duckdb);
    assert_materialization_checkpoint (duckdb.connection, 30, 3);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT COUNT(*) FROM message_flags WHERE membership_id = "
        "'mailbox:archive:account-1:journal:30:3:0' AND "
        "flag_name = '\\Seen' AND journal_offset = 30 AND "
        "journal_sequence = 3;"), ==, 1);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT COUNT(*) FROM message_keywords WHERE membership_id = "
        "'mailbox:archive:account-1:journal:30:3:0' AND "
        "keyword_name = 'project-x';"), ==, 1);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_memberships_moved_tombs_sources (void)
{
    g_autofree gchar *path = create_catalog_with_two_messages_and_archive ();
    g_autoptr (GError) error = NULL;
    WyreboxMembershipsCopiedItem items[2];
    WyreboxMembershipsCopiedPayload payload;

    fill_copy_items (items);
    payload = copy_payload (items, G_N_ELEMENTS (items));

    g_assert_true (apply_memberships_copied (path, &payload, TRUE, 30, 3,
        &error));
    g_assert_no_error (error);

    assert_mailbox_row (path, "archive:account-1", 5, ARCHIVE_ROW_5);
    assert_mailbox_row (path, "archive:account-1", 6, ARCHIVE_ROW_6);
    assert_archive_state (path, 2, 1, 1, 7);
    assert_membership_visibility (path, 1, FALSE, 30, 3);
    assert_membership_visibility (path, 2, FALSE, 30, 3);
    remove_catalog (path);
}

static void
test_memberships_copied_reapply_is_idempotent (void)
{
    g_autofree gchar *path = create_catalog_with_two_messages_and_archive ();
    g_autoptr (GError) error = NULL;
    WyreboxMembershipsCopiedItem items[2];
    WyreboxMembershipsCopiedPayload payload;

    fill_copy_items (items);
    payload = copy_payload (items, G_N_ELEMENTS (items));

    g_assert_true (apply_memberships_copied (path, &payload, FALSE, 30, 3,
        &error));
    g_assert_no_error (error);
    g_assert_true (apply_memberships_copied (path, &payload, FALSE, 30, 3,
        &error));
    g_assert_no_error (error);

    assert_mailbox_row (path, "archive:account-1", 5, ARCHIVE_ROW_5);
    assert_archive_state (path, 2, 1, 1, 7);
    remove_catalog (path);
}

static void
test_memberships_moved_reapply_is_idempotent (void)
{
    g_autofree gchar *path = create_catalog_with_two_messages_and_archive ();
    g_autoptr (GError) error = NULL;
    WyreboxMembershipsCopiedItem items[2];
    WyreboxMembershipsCopiedPayload payload;

    fill_copy_items (items);
    payload = copy_payload (items, G_N_ELEMENTS (items));

    g_assert_true (apply_memberships_copied (path, &payload, TRUE, 30, 3,
        &error));
    g_assert_no_error (error);
    g_assert_true (apply_memberships_copied (path, &payload, TRUE, 30, 3,
        &error));
    g_assert_no_error (error);

    assert_archive_state (path, 2, 1, 1, 7);
    assert_membership_visibility (path, 1, FALSE, 30, 3);
    assert_membership_visibility (path, 2, FALSE, 30, 3);
    remove_catalog (path);
}

static void
test_memberships_copied_reapply_after_later_tombstone (void)
{
    g_autofree gchar *path = create_catalog_with_two_messages_and_archive ();
    g_autoptr (GError) error = NULL;
    WyreboxMembershipsCopiedItem items[2];
    WyreboxMembershipsCopiedPayload payload;
    TestDuckdbFixture duckdb = { 0 };

    fill_copy_items (items);
    payload = copy_payload (items, G_N_ELEMENTS (items));
    g_assert_true (apply_memberships_copied (path, &payload, FALSE, 30, 3,
        &error));
    g_assert_no_error (error);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "UPDATE mailbox_memberships SET is_visible = FALSE, "
        "expunged_journal_offset = 40, expunged_journal_sequence = 4 "
        "WHERE mailbox_id = 'archive:account-1' AND uid = 5;");
    close_duckdb_fixture (&duckdb);

    g_assert_true (apply_memberships_copied (path, &payload, FALSE, 30, 3,
        &error));
    g_assert_no_error (error);
    assert_archive_state (path, 2, 1, 1, 7);
    assert_membership_visibility (path, 1, TRUE, 0, 0);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "UPDATE mailbox_memberships SET expunged_journal_sequence = 3 "
        "WHERE mailbox_id = 'archive:account-1' AND uid = 5;");
    close_duckdb_fixture (&duckdb);

    g_assert_false (apply_memberships_copied (path, &payload, FALSE, 30, 3,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    remove_catalog (path);
}

static void
test_memberships_copied_reapply_mismatch_is_invalid_data (void)
{
    g_autofree gchar *path = create_catalog_with_two_messages_and_archive ();
    g_autoptr (GError) error = NULL;
    WyreboxMembershipsCopiedItem items[2];
    WyreboxMembershipsCopiedPayload payload;

    fill_copy_items (items);
    payload = copy_payload (items, G_N_ELEMENTS (items));
    g_assert_true (apply_memberships_copied (path, &payload, FALSE, 30, 3,
        &error));
    g_assert_no_error (error);

    items[0].dst_uid = 9;
    g_assert_false (apply_memberships_copied (path, &payload, FALSE, 30, 3,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error (&error);

    items[0].dst_uid = 5;
    items[0].message_id = (char *)"journal:21:2";
    g_assert_false (apply_memberships_copied (path, &payload, FALSE, 30, 3,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);

    assert_mailbox_row (path, "archive:account-1", 5, ARCHIVE_ROW_5);
    remove_catalog (path);
}

static void
assert_copy_fails_invalid_data_without_changes (const gchar *path,
    const WyreboxMembershipsCopiedPayload *payload, gboolean is_move)
{
    g_autoptr (GError) error = NULL;

    g_assert_false (apply_memberships_copied (path, payload, is_move, 30, 3,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    assert_archive_state (path, 0, 0, 0, 0);
    assert_membership_visibility (path, 1, TRUE, 0, 0);
    assert_membership_visibility (path, 2, TRUE, 0, 0);
}

static void
test_memberships_copied_invalid_targets_fail_invalid_data (void)
{
    g_autofree gchar *path = create_catalog_with_two_messages_and_archive ();
    g_autoptr (GError) error = NULL;
    WyreboxMembershipsCopiedItem items[2];
    WyreboxMembershipsCopiedPayload payload;
    TestDuckdbFixture duckdb = { 0 };

    fill_copy_items (items);

    /* Unknown source UID in the second item rolls back the first item. */
    items[1].src_uid = 9;
    payload = copy_payload (items, G_N_ELEMENTS (items));
    assert_copy_fails_invalid_data_without_changes (path, &payload, FALSE);
    assert_copy_fails_invalid_data_without_changes (path, &payload, TRUE);

    fill_copy_items (items);
    payload = copy_payload (items, G_N_ELEMENTS (items));
    payload.source_uidvalidity = 2;
    assert_copy_fails_invalid_data_without_changes (path, &payload, FALSE);

    payload = copy_payload (items, G_N_ELEMENTS (items));
    items[1].message_id = (char *)"journal:11:1";
    assert_copy_fails_invalid_data_without_changes (path, &payload, FALSE);

    fill_copy_items (items);
    payload = copy_payload (items, G_N_ELEMENTS (items));
    payload.dest_mailbox_id = (char *)"missing:account-1";
    assert_copy_fails_invalid_data_without_changes (path, &payload, FALSE);

    payload = copy_payload (items, G_N_ELEMENTS (items));
    items[1].dst_uid = G_MAXUINT64;
    assert_copy_fails_invalid_data_without_changes (path, &payload, FALSE);

    /* A source tombstoned earlier cannot be copied or moved. */
    fill_copy_items (items);
    payload = copy_payload (items, G_N_ELEMENTS (items));
    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "UPDATE mailbox_memberships SET is_visible = FALSE, "
        "expunged_journal_offset = 25, expunged_journal_sequence = 2 "
        "WHERE mailbox_id = 'inbox:account-1' AND uid = 2;");
    close_duckdb_fixture (&duckdb);
    g_assert_false (apply_memberships_copied (path, &payload, FALSE, 30, 3,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error (&error);
    g_assert_false (apply_memberships_copied (path, &payload, TRUE, 30, 3,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    assert_archive_state (path, 0, 0, 0, 0);
    assert_membership_visibility (path, 1, TRUE, 0, 0);
    assert_membership_visibility (path, 2, FALSE, 25, 2);

    remove_catalog (path);
}

static void
test_memberships_copied_destination_uid_collision_is_invalid_data (void)
{
    g_autofree gchar *path = create_catalog_with_two_messages_and_archive ();
    g_autoptr (GError) error = NULL;
    WyreboxMembershipsCopiedItem items[2];
    WyreboxMembershipsCopiedPayload payload;

    fill_copy_items (items);
    payload = copy_payload (items, G_N_ELEMENTS (items));
    g_assert_true (apply_memberships_copied (path, &payload, FALSE, 30, 3,
        &error));
    g_assert_no_error (error);

    /* A different record may not reuse destination UID 5. */
    items[0].dst_uid = 5;
    items[1].dst_uid = 7;
    g_assert_false (apply_memberships_copied (path, &payload, FALSE, 50, 5,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    assert_archive_state (path, 2, 1, 1, 7);
    remove_catalog (path);
}

static char *append_seen_flags[] = { (char *)"\\Seen", NULL };

static WyreboxMessageAppendedPayload
message_appended_payload (const gchar *mailbox_id, guint64 uid,
    guint64 uidvalidity, const gchar *object_key, guint64 size_bytes)
{
    return (WyreboxMessageAppendedPayload) {
               .account_id = (char *)"account-1",
               .mailbox_id = (char *)mailbox_id,
               .uidvalidity = uidvalidity,
               .uid = uid,
               .object_key = (char *)object_key,
               .size_bytes = size_bytes,
               .internal_date_unix_us = 8001,
               .system_flags = append_seen_flags,
    };
}

static gboolean
apply_message_appended (const gchar *path,
    const WyreboxMessageAppendedPayload *payload, guint64 journal_offset,
    guint64 journal_sequence, gboolean advance_checkpoint, GError **error)
{
    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;

    materializer = wyrebox_delivery_materializer_new_duckdb (path, error);
    if (materializer == NULL)
        return FALSE;

    return wyrebox_delivery_materializer_apply_message_appended (materializer,
               payload, journal_offset, journal_sequence, advance_checkpoint,
               error);
}

#define APPEND_ARCHIVE_ROW_5 \
        "mailbox:archive:account-1:journal:30:3:0|journal:30:3|8001|30:3:0|true"

static void
test_message_appended_adds_destination_membership (void)
{
    g_autofree gchar *path = create_catalog_with_two_messages_and_archive ();
    g_autoptr (GError) error = NULL;
    WyreboxMessageAppendedPayload payload;
    TestDuckdbFixture duckdb = { 0 };

    payload = message_appended_payload ("archive:account-1", 5, 1,
            "sha256:third", 303);
    g_assert_true (apply_message_appended (path, &payload, 30, 3, TRUE,
        &error));
    g_assert_no_error (error);

    assert_mailbox_row (path, "archive:account-1", 5, APPEND_ARCHIVE_ROW_5);
    assert_archive_state (path, 1, 1, 0, 0);

    open_duckdb_fixture (path, &duckdb);
    assert_materialization_checkpoint (duckdb.connection, 30, 3);
    g_assert_cmpuint (query_uint64 (duckdb.connection,
        "SELECT COUNT(*) FROM message_flags WHERE membership_id = "
        "'mailbox:archive:account-1:journal:30:3:0' AND "
        "flag_name = '\\Seen';"), ==, 1);
    close_duckdb_fixture (&duckdb);
    remove_catalog (path);
}

static void
test_message_appended_creates_unmaterialized_inbox (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_autoptr (GError) error = NULL;
    WyreboxMessageAppendedPayload payload;
    TestDuckdbFixture duckdb = { 0 };

    payload = message_appended_payload ("inbox:account-1", 1, 1,
            "sha256:first", 101);
    g_assert_true (apply_message_appended (path, &payload, 11, 1, TRUE,
        &error));
    g_assert_no_error (error);

    open_duckdb_fixture (path, &duckdb);
    assert_query_string (duckdb.connection,
        "SELECT mailbox_id FROM mailboxes WHERE account_id = 'account-1' "
        "AND imap_name = 'INBOX';", "inbox:account-1");
    assert_query_string (duckdb.connection,
        "SELECT membership_id || '|' || CAST(uid AS VARCHAR) || '|' || "
        "CAST(journal_item AS VARCHAR) FROM mailbox_memberships "
        "WHERE mailbox_id = 'inbox:account-1';",
        "mailbox:inbox:account-1:journal:11:1:0|1|0");
    close_duckdb_fixture (&duckdb);
    remove_catalog (path);
}

/*
 * A journaled APPEND to the fallback INBOX id must not create a second INBOX
 * when the account's INBOX is an existing row of another case.
 */
static void
test_message_appended_refuses_fallback_beside_inbox_variant (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_autoptr (GError) error = NULL;
    WyreboxMessageAppendedPayload payload;
    TestDuckdbFixture duckdb = { 0 };

    seed_account_mailboxes (path,
        "('mailbox-legacy', 'account-1', 'Inbox', TRUE, TRUE)");
    payload = message_appended_payload ("inbox:account-1", 1, 1,
            "sha256:first", 101);
    g_assert_false (apply_message_appended (path, &payload, 11, 1, TRUE,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_assert_nonnull (strstr (error->message, "mailbox-legacy"));

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "mailboxes", 1);
    assert_table_count (duckdb.connection, "mailbox_memberships", 0);
    close_duckdb_fixture (&duckdb);
    remove_catalog (path);
}

/* An ambiguous INBOX refuses the APPEND too, and changes nothing. */
static void
test_message_appended_refuses_ambiguous_inbox (void)
{
    g_autofree gchar *path = create_bootstrap_catalog ();
    g_autoptr (GError) error = NULL;
    WyreboxMessageAppendedPayload payload;
    TestDuckdbFixture duckdb = { 0 };

    seed_account_mailboxes (path,
        "('mailbox-legacy', 'account-1', 'Inbox', TRUE, TRUE),"
        "('mailbox-lower', 'account-1', 'inbox', TRUE, TRUE)");
    payload = message_appended_payload ("inbox:account-1", 1, 1,
            "sha256:first", 101);
    g_assert_false (apply_message_appended (path, &payload, 11, 1, TRUE,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_assert_nonnull (strstr (error->message, "differ only in case"));

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "mailboxes", 2);
    assert_table_count (duckdb.connection, "mailbox_memberships", 0);
    close_duckdb_fixture (&duckdb);
    remove_catalog (path);
}

static void
test_message_appended_reapply_is_idempotent (void)
{
    g_autofree gchar *path = create_catalog_with_two_messages_and_archive ();
    g_autoptr (GError) error = NULL;
    WyreboxMessageAppendedPayload payload;

    payload = message_appended_payload ("archive:account-1", 5, 1,
            "sha256:third", 303);
    g_assert_true (apply_message_appended (path, &payload, 30, 3, TRUE,
        &error));
    g_assert_no_error (error);
    g_assert_true (apply_message_appended (path, &payload, 30, 3, TRUE,
        &error));
    g_assert_no_error (error);

    assert_mailbox_row (path, "archive:account-1", 5, APPEND_ARCHIVE_ROW_5);
    assert_archive_state (path, 1, 1, 0, 0);
    remove_catalog (path);
}

static void
test_message_appended_reapply_after_later_tombstone (void)
{
    g_autofree gchar *path = create_catalog_with_two_messages_and_archive ();
    g_autoptr (GError) error = NULL;
    WyreboxMessageAppendedPayload payload;
    TestDuckdbFixture duckdb = { 0 };

    payload = message_appended_payload ("archive:account-1", 5, 1,
            "sha256:third", 303);
    g_assert_true (apply_message_appended (path, &payload, 30, 3, TRUE,
        &error));
    g_assert_no_error (error);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "UPDATE mailbox_memberships SET is_visible = FALSE, "
        "expunged_journal_offset = 40, expunged_journal_sequence = 4 "
        "WHERE mailbox_id = 'archive:account-1' AND uid = 5;");
    close_duckdb_fixture (&duckdb);

    g_assert_true (apply_message_appended (path, &payload, 30, 3, TRUE,
        &error));
    g_assert_no_error (error);
    assert_archive_state (path, 1, 1, 0, 0);

    open_duckdb_fixture (path, &duckdb);
    execute_sql (duckdb.connection,
        "UPDATE mailbox_memberships SET expunged_journal_sequence = 3 "
        "WHERE mailbox_id = 'archive:account-1' AND uid = 5;");
    close_duckdb_fixture (&duckdb);

    g_assert_false (apply_message_appended (path, &payload, 30, 3, TRUE,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    remove_catalog (path);
}

static void
test_message_appended_reapply_mismatch_is_invalid_data (void)
{
    g_autofree gchar *path = create_catalog_with_two_messages_and_archive ();
    g_autoptr (GError) error = NULL;
    WyreboxMessageAppendedPayload payload;

    payload = message_appended_payload ("archive:account-1", 5, 1,
            "sha256:third", 303);
    g_assert_true (apply_message_appended (path, &payload, 30, 3, TRUE,
        &error));
    g_assert_no_error (error);

    payload.uid = 6;
    g_assert_false (apply_message_appended (path, &payload, 30, 3, TRUE,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);

    assert_mailbox_row (path, "archive:account-1", 5, APPEND_ARCHIVE_ROW_5);
    remove_catalog (path);
}

static void
test_message_appended_missing_mailbox_fails_invalid_data (void)
{
    g_autofree gchar *path = create_catalog_with_two_messages_and_archive ();
    g_autoptr (GError) error = NULL;
    WyreboxMessageAppendedPayload payload;

    payload = message_appended_payload ("missing:account-1", 5, 1,
            "sha256:third", 303);
    g_assert_false (apply_message_appended (path, &payload, 30, 3, TRUE,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    assert_archive_state (path, 0, 0, 0, 0);
    remove_catalog (path);
}

static void
test_message_appended_wrong_uidvalidity_fails_invalid_data (void)
{
    g_autofree gchar *path = create_catalog_with_one_inbox_message ();
    g_autoptr (GError) error = NULL;
    WyreboxMessageAppendedPayload payload;

    payload = message_appended_payload ("inbox:account-1", 2, 2,
            "sha256:second", 202);
    g_assert_false (apply_message_appended (path, &payload, 30, 3, TRUE,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    assert_membership_visibility (path, 1, TRUE, 0, 0);
    remove_catalog (path);
}

static gboolean
apply_fact_mutation (const gchar *path, WyreboxDaemonFactMutationKind kind,
    const gchar *scope_id, const gchar *const *arguments,
    guint64 journal_offset, guint64 journal_sequence,
    gboolean advance_checkpoint, GError **error)
{
    WyreboxDaemonFactMutationRequest mutation = {
        .mutation = kind,
        .predicate_id = (char *)"project_keyword",
        .scope_id = (char *)scope_id,
        .arguments = (char **)arguments,
    };
    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;

    materializer = wyrebox_delivery_materializer_new_duckdb (path, error);
    if (materializer == NULL)
        return FALSE;

    return wyrebox_delivery_materializer_apply_fact_mutation (materializer,
               &mutation, journal_offset, journal_sequence, advance_checkpoint,
               error);
}

static void
apply_fact_mutation_ok (const gchar *path, WyreboxDaemonFactMutationKind kind,
    const gchar *const *arguments, guint64 journal_offset,
    guint64 journal_sequence)
{
    g_autoptr (GError) error = NULL;

    g_assert_true (apply_fact_mutation (path, kind, "account-1", arguments,
        journal_offset, journal_sequence, TRUE, &error));
    g_assert_no_error (error);
}

/*
 * One line per message_facts row, ordered by fact_id, without the fact_id.
 */
static gchar *
message_facts_state (const gchar *path)
{
    TestDuckdbFixture duckdb = { 0 };
    gchar *state = NULL;

    open_duckdb_fixture (path, &duckdb);
    state = query_string (duckdb.connection,
            "SELECT COALESCE(string_agg(account_id || '|' || message_id || "
            "'|' || object_id || '|' || predicate || '|' || args_json || "
            "'|' || source || '|' || confidence_ppm || '|' || "
            "created_at_unix_us || '|' || retracted_at_unix_us || '|' || "
            "journal_offset || ':' || journal_sequence, ';' "
            "ORDER BY fact_id), '') FROM message_facts;");
    close_duckdb_fixture (&duckdb);

    return state;
}

#define PROJECT_FACT \
        "account-1|journal:11:1|sha256:first|project_keyword|" \
        "[\"journal:11:1\",\"view-projects\"]|fact-mutation:account-1|1000000|"

static void
test_fact_mutation_insert_retract_reinsert (void)
{
    g_autofree gchar *path = create_catalog_with_one_inbox_message ();
    const gchar *const arguments[] = { "journal:11:1", "view-projects", NULL };
    TestDuckdbFixture duckdb = { 0 };
    g_autofree gchar *fact_id = NULL;
    g_autofree gchar *state = NULL;

    apply_fact_mutation_ok (path, WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        arguments, 30, 2);
    state = message_facts_state (path);
    g_assert_cmpstr (state, ==, PROJECT_FACT "2|0|30:2");

    open_duckdb_fixture (path, &duckdb);
    fact_id = query_string (duckdb.connection,
            "SELECT fact_id FROM message_facts;");
    assert_materialization_checkpoint (duckdb.connection, 30, 2);
    close_duckdb_fixture (&duckdb);
    g_assert_true (g_str_has_prefix (fact_id, "fact:"));
    g_assert_cmpuint (strlen (fact_id), ==, strlen ("fact:") + 64);

    apply_fact_mutation_ok (path, WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        arguments, 35, 3);
    g_clear_pointer (&state, g_free);
    state = message_facts_state (path);
    g_assert_cmpstr (state, ==, PROJECT_FACT "2|0|30:2");

    apply_fact_mutation_ok (path, WYREBOX_DAEMON_FACT_MUTATION_RETRACT,
        arguments, 40, 4);
    g_clear_pointer (&state, g_free);
    state = message_facts_state (path);
    g_assert_cmpstr (state, ==, PROJECT_FACT "2|4|40:4");

    apply_fact_mutation_ok (path, WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        arguments, 50, 5);
    g_clear_pointer (&state, g_free);
    state = message_facts_state (path);
    g_assert_cmpstr (state, ==, PROJECT_FACT "5|0|50:5");

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "message_facts", 1);
    assert_materialization_checkpoint (duckdb.connection, 50, 5);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
apply_fact_mutation_sequence (const gchar *path, guint first, guint last)
{
    static const gchar *const first_fact[] = {
        "journal:11:1", "view-projects", NULL
    };
    static const gchar *const second_fact[] = {
        "journal:11:1", "view-ops", NULL
    };
    static const struct
    {
        WyreboxDaemonFactMutationKind kind;
        const gchar *const *arguments;
    } mutations[] = {
        {WYREBOX_DAEMON_FACT_MUTATION_INSERT, first_fact},
        {WYREBOX_DAEMON_FACT_MUTATION_INSERT, second_fact},
        {WYREBOX_DAEMON_FACT_MUTATION_RETRACT, first_fact},
        {WYREBOX_DAEMON_FACT_MUTATION_INSERT, first_fact},
        {WYREBOX_DAEMON_FACT_MUTATION_RETRACT, second_fact},
    };

    for (guint i = first; i <= last; i++) {
        apply_fact_mutation_ok (path, mutations[i].kind,
            mutations[i].arguments, 100 + 10 * i, 10 + i);
    }
}

static void
test_fact_mutation_suffix_reapply_is_idempotent (void)
{
    g_autofree gchar *path = create_catalog_with_one_inbox_message ();
    g_autofree gchar *expected = NULL;

    apply_fact_mutation_sequence (path, 0, 4);
    expected = message_facts_state (path);

    for (guint first = 0; first <= 4; first++) {
        g_autofree gchar *state = NULL;

        apply_fact_mutation_sequence (path, first, 4);
        state = message_facts_state (path);
        g_assert_cmpstr (state, ==, expected);
    }

    remove_catalog (path);
}

static void
test_fact_mutation_escapes_arguments_and_tolerates_unknown_message (void)
{
    g_autofree gchar *path = create_catalog_with_one_inbox_message ();
    const gchar *const arguments[] = {
        "journal:99:9", "say \"hi\"\\\n\x01", NULL
    };
    const gchar *const no_arguments[] = { NULL };
    TestDuckdbFixture duckdb = { 0 };

    apply_fact_mutation_ok (path, WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        arguments, 30, 2);
    apply_fact_mutation_ok (path, WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        no_arguments, 40, 3);

    open_duckdb_fixture (path, &duckdb);
    assert_query_string (duckdb.connection,
        "SELECT message_id || '|' || object_id || '|' || args_json "
        "FROM message_facts WHERE journal_sequence = 2;",
        "journal:99:9||[\"journal:99:9\",\"say \\\"hi\\\"\\\\\\n\\u0001\"]");
    assert_query_string (duckdb.connection,
        "SELECT message_id || '|' || object_id || '|' || args_json "
        "FROM message_facts WHERE journal_sequence = 3;", "||[]");
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_fact_mutation_without_scope_is_invalid_data (void)
{
    g_autofree gchar *path = create_catalog_with_one_inbox_message ();
    const gchar *const arguments[] = { "journal:11:1", "view-projects", NULL };
    g_autoptr (GError) error = NULL;
    TestDuckdbFixture duckdb = { 0 };

    g_assert_false (apply_fact_mutation (path,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT, "", arguments, 30, 2, TRUE,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "message_facts", 0);
    assert_materialization_checkpoint (duckdb.connection, 11, 1);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_fact_mutation_without_checkpoint_keeps_checkpoint (void)
{
    g_autofree gchar *path = create_catalog_with_one_inbox_message ();
    const gchar *const arguments[] = { "journal:11:1", "view-projects", NULL };
    g_autoptr (GError) error = NULL;
    TestDuckdbFixture duckdb = { 0 };

    g_assert_true (apply_fact_mutation (path,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT, "account-1", arguments, 30, 2,
        FALSE, &error));
    g_assert_no_error (error);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "message_facts", 1);
    assert_materialization_checkpoint (duckdb.connection, 11, 1);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static gchar *
create_current_catalog_with_one_inbox_message (void)
{
    g_autofree gchar *dir = NULL;
    g_autofree gchar *path = NULL;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (WyreboxSchemaMigration) migration = NULL;
    g_auto (WyreboxDeliveryProjectionList) projection = { 0 };

    dir = g_dir_make_tmp ("wyrebox-delivery-materializer-XXXXXX", &error);
    g_assert_no_error (error);
    path = g_build_filename (dir, "catalog.duckdb", NULL);
    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    migration = wyrebox_schema_migration_new ();
    g_assert_true (wyrebox_schema_migration_run_store_to_current (migration,
        store, FALSE, &error));
    g_assert_no_error (error);
    g_clear_object (&store);

    append_projection_record (&projection, "sha256:first", 101, 1001, 11, 1);
    apply_projection_to_account_inbox (path, "account-1", &projection);
    return g_steal_pointer (&path);
}

static WyreboxFactRecord *
new_extracted_fact (const gchar *predicate, const gchar *source,
    const gchar *value)
{
    const gchar *args[] = { "journal:11:1", value, NULL };
    WyreboxFactRecord *fact = g_new0 (WyreboxFactRecord, 1);
    g_autoptr (GError) error = NULL;

    g_assert_true (wyrebox_fact_record_init (fact, predicate, args, source,
        1000000, 5, &error));
    g_assert_no_error (error);
    return fact;
}

static gboolean
apply_facts_extracted (const gchar *path, const gchar *subject,
    guint64 journal_offset, guint64 journal_sequence,
    gboolean advance_checkpoint, GError **error)
{
    g_auto (WyreboxFactsExtractedPayload) payload = { 0 };
    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;

    payload.account_id = g_strdup ("account-1");
    payload.message_id = g_strdup ("journal:11:1");
    payload.extracted_at_unix_us = 5;
    payload.facts = g_ptr_array_new_with_free_func
            (wyrebox_facts_extracted_payload_fact_free);
    g_ptr_array_add (payload.facts, new_extracted_fact ("message_id",
        "header:message-id", "<root@example.test>"));
    g_ptr_array_add (payload.facts, new_extracted_fact ("project_keyword",
        "dictionary:subject:apollo", subject));

    materializer = wyrebox_delivery_materializer_new_duckdb (path, error);
    if (materializer == NULL)
        return FALSE;

    return wyrebox_delivery_materializer_apply_facts_extracted (materializer,
               &payload, journal_offset, journal_sequence, advance_checkpoint,
               error);
}

static gchar *
fact_extractions_state (const gchar *path)
{
    TestDuckdbFixture duckdb = { 0 };
    gchar *state = NULL;

    open_duckdb_fixture (path, &duckdb);
    state = query_string (duckdb.connection,
            "SELECT COALESCE(string_agg(account_id || '|' || message_id || "
            "'|' || fact_count || '|' || journal_offset || ':' || "
            "journal_sequence, ';' ORDER BY message_id), '') "
            "FROM message_fact_extractions;");
    close_duckdb_fixture (&duckdb);

    return state;
}

static void
test_facts_extracted_materializes_facts_and_marker (void)
{
    g_autofree gchar *path = create_current_catalog_with_one_inbox_message ();
    g_autoptr (GError) error = NULL;
    g_autofree gchar *facts = NULL;
    g_autofree gchar *marker = NULL;
    TestDuckdbFixture duckdb = { 0 };

    g_assert_true (apply_facts_extracted (path, "apollo", 30, 2, TRUE,
        &error));
    g_assert_no_error (error);
    facts = message_facts_state (path);
    marker = fact_extractions_state (path);
    g_assert_cmpstr (marker, ==, "account-1|journal:11:1|2|30:2");
    open_duckdb_fixture (path, &duckdb);
    assert_query_string (duckdb.connection,
        "SELECT string_agg(account_id || '|' || object_id || '|' || "
        "predicate || '|' || args_json || '|' || source || '|' || "
        "created_at_unix_us || '|' || retracted_at_unix_us, ';' "
        "ORDER BY predicate) FROM message_facts;",
        "account-1|sha256:first|message_id|"
        "[\"journal:11:1\",\"<root@example.test>\"]|header:message-id|2|0;"
        "account-1|sha256:first|project_keyword|"
        "[\"journal:11:1\",\"apollo\"]|dictionary:subject:apollo|2|0");
    assert_materialization_checkpoint (duckdb.connection, 30, 2);
    close_duckdb_fixture (&duckdb);

    g_assert_true (apply_facts_extracted (path, "apollo", 30, 2, TRUE,
        &error));
    g_assert_no_error (error);
    g_assert_true (apply_facts_extracted (path, "hermes", 40, 3, TRUE,
        &error));
    g_assert_no_error (error);
    {
        g_autofree gchar *facts_after = message_facts_state (path);
        g_autofree gchar *marker_after = fact_extractions_state (path);

        g_assert_cmpstr (facts_after, ==, facts);
        g_assert_cmpstr (marker_after, ==, marker);
    }

    remove_catalog (path);
}

static void
test_facts_extracted_without_checkpoint_keeps_checkpoint (void)
{
    g_autofree gchar *path = create_current_catalog_with_one_inbox_message ();
    g_autoptr (GError) error = NULL;
    TestDuckdbFixture duckdb = { 0 };

    g_assert_true (apply_facts_extracted (path, "apollo", 30, 2, FALSE,
        &error));
    g_assert_no_error (error);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "message_fact_extractions", 1);
    assert_materialization_checkpoint (duckdb.connection, 11, 1);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static gboolean
apply_membership_change (const gchar *path, const gchar *membership_id,
    guint64 uid, guint64 uidvalidity, gboolean is_visible,
    guint64 journal_sequence, GError **error)
{
    WyreboxDerivedViewMembershipChangedPayload payload = {
        .account_id = (char *)"account-1",
        .view_id = (char *)"projects",
        .message_id = (char *)"journal:11:1",
        .membership_id = (char *)membership_id,
        .rule_version_hash = (char *)"rules-1",
        .uid = uid,
        .uidvalidity = uidvalidity,
        .is_visible = is_visible,
        .materialized_at_unix_us = 100 + journal_sequence,
    };
    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;

    materializer = wyrebox_delivery_materializer_new_duckdb (path, error);
    if (materializer == NULL)
        return FALSE;

    return wyrebox_delivery_materializer_apply_membership_change
               (materializer, &payload, 10 * journal_sequence,
               journal_sequence, TRUE, error);
}

static gchar *
derived_view_state (const gchar *path)
{
    TestDuckdbFixture duckdb = { 0 };
    gchar *state = NULL;

    open_duckdb_fixture (path, &duckdb);
    state = query_string (duckdb.connection,
            "SELECT COALESCE((SELECT string_agg(membership_id || '|' || "
            "message_id || '|' || uid || '|' || is_visible || '|' || "
            "rule_version_hash, ';' ORDER BY uid) "
            "FROM derived_view_memberships), '') || '#' || "
            "COALESCE((SELECT uidnext || '|' || uidvalidity "
            "FROM mailbox_uid_state WHERE namespace_kind = 'derived_view' "
            "AND namespace_id = 'projects'), '');");
    close_duckdb_fixture (&duckdb);

    return state;
}

static void
test_membership_change_restores_uid_state (void)
{
    g_autofree gchar *path = create_current_catalog_with_one_inbox_message ();
    g_autoptr (GError) error = NULL;
    g_autofree gchar *state = NULL;

    g_assert_true (apply_membership_change (path, "m-1", 3, 77, TRUE, 2,
        &error));
    g_assert_no_error (error);
    state = derived_view_state (path);
    g_assert_cmpstr (state, ==, "m-1|journal:11:1|3|true|rules-1#4|77");

    g_assert_true (apply_membership_change (path, "m-1", 3, 77, FALSE, 3,
        &error));
    g_assert_no_error (error);
    g_clear_pointer (&state, g_free);
    state = derived_view_state (path);
    g_assert_cmpstr (state, ==, "m-1|journal:11:1|3|false|rules-1#4|77");

    g_assert_true (apply_membership_change (path, "m-1", 3, 77, TRUE, 2,
        &error));
    g_assert_no_error (error);
    g_clear_pointer (&state, g_free);
    state = derived_view_state (path);
    g_assert_cmpstr (state, ==, "m-1|journal:11:1|3|true|rules-1#4|77");

    remove_catalog (path);
}

static void
test_membership_change_conflicts_are_invalid_data (void)
{
    g_autofree gchar *path = create_current_catalog_with_one_inbox_message ();
    g_autoptr (GError) error = NULL;
    g_autofree gchar *before = NULL;
    g_autofree gchar *after = NULL;

    g_assert_true (apply_membership_change (path, "m-1", 3, 77, TRUE, 2,
        &error));
    g_assert_no_error (error);
    before = derived_view_state (path);

    g_assert_false (apply_membership_change (path, "m-1", 5, 77, TRUE, 3,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error (&error);
    g_assert_false (apply_membership_change (path, "m-2", 3, 77, TRUE, 3,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error (&error);
    g_assert_false (apply_membership_change (path, "m-1", 3, 78, TRUE, 3,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);

    after = derived_view_state (path);
    g_assert_cmpstr (after, ==, before);

    remove_catalog (path);
}

#define MATERIALIZER_GUID_A "01890a5d-ac96-774b-bcce-b302099a8057"
#define MATERIALIZER_GUID_B "01890a5d-ac96-774b-8cce-b302099a8058"

static gboolean
apply_mailbox_identity (const gchar *path, const gchar *account_id,
    WyreboxMailboxIdentityNamespaceKind kind, const gchar *namespace_id,
    const gchar *guid, guint64 journal_offset, guint64 journal_sequence,
    gboolean advance_checkpoint, GError **error)
{
    WyreboxMailboxIdentityAssignedPayload payload = {
        .account_id = (char *)account_id,
        .namespace_kind = kind,
        .namespace_id = (char *)namespace_id,
        .mailbox_guid = (char *)guid,
    };
    g_autoptr (WyreboxDeliveryMaterializer) materializer = NULL;

    materializer = wyrebox_delivery_materializer_new_duckdb (path, error);
    if (materializer == NULL)
        return FALSE;

    return
        wyrebox_delivery_materializer_apply_mailbox_identity_assigned
            (materializer, &payload, journal_offset, journal_sequence,
            advance_checkpoint, error);
}

static gchar *
mailbox_identities_state (const gchar *path)
{
    TestDuckdbFixture duckdb = { 0 };
    gchar *state = NULL;

    open_duckdb_fixture (path, &duckdb);
    state = query_string (duckdb.connection,
            "SELECT COALESCE(string_agg(account_id || '|' || namespace_kind "
            "|| '|' || namespace_id || '|' || mailbox_guid || '|' || "
            "journal_offset || ':' || journal_sequence, ';' "
            "ORDER BY account_id, namespace_kind, namespace_id), '') "
            "FROM mailbox_identities;");
    close_duckdb_fixture (&duckdb);

    return state;
}

static void
assert_checkpoint_at (const gchar *path, guint64 offset, guint64 sequence)
{
    TestDuckdbFixture duckdb = { 0 };

    open_duckdb_fixture (path, &duckdb);
    assert_materialization_checkpoint (duckdb.connection, offset, sequence);
    close_duckdb_fixture (&duckdb);
}

static void
test_mailbox_identity_first_wins (void)
{
    g_autofree gchar *path = create_current_catalog_with_one_inbox_message ();
    g_autofree gchar *state = NULL;
    g_autoptr (GError) error = NULL;
    static const gchar *expected =
        "account-1|derived_view|projects|" MATERIALIZER_GUID_B "|40:3;"
        "account-1|mailbox|inbox:account-1|" MATERIALIZER_GUID_A "|30:2";

    g_assert_true (apply_mailbox_identity (path, "account-1",
        WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, "inbox:account-1",
        MATERIALIZER_GUID_A, 30, 2, TRUE, &error));
    g_assert_no_error (error);
    g_assert_true (apply_mailbox_identity (path, "account-1",
        WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW, "projects",
        MATERIALIZER_GUID_B, 40, 3, TRUE, &error));
    g_assert_no_error (error);
    state = mailbox_identities_state (path);
    g_assert_cmpstr (state, ==, expected);
    assert_checkpoint_at (path, 40, 3);

    /* Re-applying the first record changes nothing. */
    g_assert_true (apply_mailbox_identity (path, "account-1",
        WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, "inbox:account-1",
        MATERIALIZER_GUID_A, 30, 2, FALSE, &error));
    g_assert_no_error (error);
    /*
     * A later record for an existing key keeps the first GUID, even with a
     * GUID that is bound elsewhere, and still moves the checkpoint.
     */
    g_assert_true (apply_mailbox_identity (path, "account-1",
        WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, "inbox:account-1",
        MATERIALIZER_GUID_B, 50, 4, TRUE, &error));
    g_assert_no_error (error);
    {
        g_autofree gchar *after = mailbox_identities_state (path);

        g_assert_cmpstr (after, ==, expected);
    }
    assert_checkpoint_at (path, 50, 4);

    remove_catalog (path);
}

static void
test_mailbox_identity_guid_clash_rolls_back (void)
{
    g_autofree gchar *path = create_current_catalog_with_one_inbox_message ();
    g_autofree gchar *state = NULL;
    g_autoptr (GError) error = NULL;

    g_assert_true (apply_mailbox_identity (path, "account-1",
        WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, "inbox:account-1",
        MATERIALIZER_GUID_A, 30, 2, TRUE, &error));
    g_assert_no_error (error);

    g_assert_false (apply_mailbox_identity (path, "account-2",
        WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, "inbox:account-2",
        MATERIALIZER_GUID_A, 40, 3, TRUE, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_assert_nonnull (strstr (error->message, MATERIALIZER_GUID_A));
    g_assert_nonnull (strstr (error->message, "already bound"));

    state = mailbox_identities_state (path);
    g_assert_cmpstr (state, ==,
        "account-1|mailbox|inbox:account-1|" MATERIALIZER_GUID_A "|30:2");
    assert_checkpoint_at (path, 30, 2);

    remove_catalog (path);
}

static void
test_mailbox_identity_without_checkpoint_keeps_checkpoint (void)
{
    g_autofree gchar *path = create_current_catalog_with_one_inbox_message ();
    g_autoptr (GError) error = NULL;
    TestDuckdbFixture duckdb = { 0 };

    g_assert_true (apply_mailbox_identity (path, "account-1",
        WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, "inbox:account-1",
        MATERIALIZER_GUID_A, 30, 2, FALSE, &error));
    g_assert_no_error (error);

    open_duckdb_fixture (path, &duckdb);
    assert_table_count (duckdb.connection, "mailbox_identities", 1);
    assert_materialization_checkpoint (duckdb.connection, 11, 1);
    close_duckdb_fixture (&duckdb);

    remove_catalog (path);
}

static void
test_mailbox_identity_rejects_invalid_payload (void)
{
    g_autofree gchar *path = create_current_catalog_with_one_inbox_message ();
    g_autofree gchar *state = NULL;
    struct
    {
        const gchar *account_id;
        WyreboxMailboxIdentityNamespaceKind kind;
        const gchar *namespace_id;
        const gchar *guid;
        guint64 sequence;
    } cases[] = {
        {"", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, "inbox:account-1",
         MATERIALIZER_GUID_A, 2},
        {"account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, "",
         MATERIALIZER_GUID_A, 2},
        {"account-1", (WyreboxMailboxIdentityNamespaceKind)0,
         "inbox:account-1", MATERIALIZER_GUID_A, 2},
        {"account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
         "inbox:account-1", "01890A5D-AC96-774B-BCCE-B302099A8057", 2},
        {"account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
         "inbox:account-1", MATERIALIZER_GUID_A, 0},
    };

    for (gsize i = 0; i < G_N_ELEMENTS (cases); i++) {
        g_autoptr (GError) error = NULL;

        g_assert_false (apply_mailbox_identity (path, cases[i].account_id,
            cases[i].kind, cases[i].namespace_id, cases[i].guid, 30,
            cases[i].sequence, TRUE, &error));
        g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    }

    state = mailbox_identities_state (path);
    g_assert_cmpstr (state, ==, "");
    assert_checkpoint_at (path, 11, 1);

    remove_catalog (path);
}

int
main (int argc, char **argv)
{
    g_test_init (&argc, &argv, NULL);

    g_test_add_func ("/ingestion/delivery-materializer/happy-path-inbox",
        test_happy_path_materializes_inbox);
    g_test_add_func ("/ingestion/delivery-materializer/sender-domain",
        test_sender_domain_is_materialized_from_from_addr);
    g_test_add_func ("/ingestion/delivery-materializer/header-spans",
        test_header_spans_are_materialized);
    g_test_add_func ("/ingestion/delivery-materializer/duplicate-object",
        test_duplicate_object_materializes_distinct_messages);
    g_test_add_func ("/ingestion/delivery-materializer/date-unix-us",
        test_date_unix_us_is_materialized_from_rfc5322_date);
    g_test_add_func ("/ingestion/delivery-materializer/date-null",
        test_missing_and_malformed_dates_materialize_null);
    g_test_add_func ("/ingestion/delivery-materializer/date-idempotent",
        test_reapply_projection_with_date_is_idempotent);
    g_test_add_func ("/ingestion/delivery-materializer/date-conflict",
        test_divergent_message_header_date_conflicts);
    g_test_add_func ("/ingestion/delivery-materializer/idempotent-reapply",
        test_reapply_projection_is_idempotent);
    g_test_add_func ("/ingestion/delivery-materializer/shared-instance",
        test_shares_instance_with_open_catalog_handle);
    g_test_add_func ("/ingestion/delivery-materializer/inbox-created",
        test_apply_to_inbox_creates_account_inbox);
    g_test_add_func ("/ingestion/delivery-materializer/inbox-reused",
        test_apply_to_inbox_reuses_existing_inbox_row);
    g_test_add_func ("/ingestion/delivery-materializer/"
        "inbox-reused-whatever-its-case",
        test_apply_to_inbox_reuses_inbox_row_of_any_case);
    g_test_add_func ("/ingestion/delivery-materializer/"
        "inbox-case-variants-rejected",
        test_apply_to_inbox_rejects_inbox_case_variants);
    g_test_add_func ("/ingestion/delivery-materializer/"
        "inbox-exact-row-wins-over-case-variants",
        test_apply_to_inbox_prefers_exact_inbox_row);
    g_test_add_func ("/ingestion/delivery-materializer/"
        "inbox-ignores-non-ascii-lookalikes",
        test_resolve_inbox_id_ignores_non_ascii_lookalikes);
    g_test_add_func ("/ingestion/delivery-materializer/"
        "message-appended-refuses-fallback-beside-inbox-variant",
        test_message_appended_refuses_fallback_beside_inbox_variant);
    g_test_add_func ("/ingestion/delivery-materializer/"
        "message-appended-refuses-ambiguous-inbox",
        test_message_appended_refuses_ambiguous_inbox);
    g_test_add_func (
        "/ingestion/delivery-materializer/inbox-without-checkpoint",
        test_apply_to_inbox_without_checkpoint_keeps_checkpoint);
    g_test_add_func (
        "/ingestion/delivery-materializer/inbox-constraint-invalid",
        test_apply_to_inbox_constraint_violation_is_invalid_data);
    g_test_add_func ("/ingestion/delivery-materializer/membership-attributes",
        test_duplicate_object_allows_membership_scoped_attributes);
    g_test_add_func ("/ingestion/delivery-materializer/divergent-mailbox",
        test_divergent_mailbox_conflict_rolls_back);
    g_test_add_func ("/ingestion/delivery-materializer/divergent-object",
        test_divergent_object_conflict_rolls_back);
    g_test_add_func ("/ingestion/delivery-materializer/divergent-message",
        test_divergent_message_conflict_rolls_back);
    g_test_add_func (
        "/ingestion/delivery-materializer/divergent-message-headers",
        test_divergent_message_headers_conflict_rolls_back);
    g_test_add_func ("/ingestion/delivery-materializer/divergent-membership",
        test_divergent_membership_conflict_rolls_back);
    g_test_add_func ("/ingestion/delivery-materializer/preserve-membership-uid",
        test_existing_membership_uid_is_preserved);
    g_test_add_func ("/ingestion/delivery-materializer/wrong-uidvalidity",
        test_wrong_uidvalidity_rolls_back);
    g_test_add_func ("/ingestion/delivery-materializer/stale-uidnext",
        test_stale_uidnext_rolls_back);
    g_test_add_func ("/ingestion/delivery-materializer/suffix-overlap",
        test_suffix_overlap_apply_preserves_existing_uids);
    g_test_add_func ("/ingestion/delivery-materializer/rollback-later-failure",
        test_later_record_failure_rolls_back_apply);

    g_test_add_func ("/ingestion/delivery-materializer/flag-change-modes",
        test_flag_change_set_clear_replace);
    g_test_add_func (
        "/ingestion/delivery-materializer/flag-change-keyword-case",
        test_flag_change_keyword_case_keeps_first_spelling);
    g_test_add_func ("/ingestion/delivery-materializer/flag-change-suffix",
        test_flag_change_suffix_reapply_is_idempotent);
    g_test_add_func ("/ingestion/delivery-materializer/flag-change-unknown",
        test_flag_change_unknown_target_is_invalid_data);
    g_test_add_func (
        "/ingestion/delivery-materializer/flag-change-without-checkpoint",
        test_flag_change_without_checkpoint_keeps_checkpoint);
    g_test_add_func (
        "/ingestion/delivery-materializer/memberships-expunged",
        test_memberships_expunged_tombs_visible_uids);
    g_test_add_func (
        "/ingestion/delivery-materializer/memberships-expunged-reapply",
        test_memberships_expunged_reapply_same_record_is_noop);
    g_test_add_func (
        "/ingestion/delivery-materializer/delivery-reapply-after-tombstone",
        test_delivery_reapply_after_later_tombstone_is_accepted);
    g_test_add_func (
        "/ingestion/delivery-materializer/memberships-expunged-unknown",
        test_memberships_expunged_unknown_target_is_invalid_data);
    g_test_add_func (
        "/ingestion/delivery-materializer/memberships-copied",
        test_memberships_copied_adds_destination_rows);
    g_test_add_func (
        "/ingestion/delivery-materializer/memberships-moved",
        test_memberships_moved_tombs_sources);
    g_test_add_func (
        "/ingestion/delivery-materializer/memberships-copied-reapply",
        test_memberships_copied_reapply_is_idempotent);
    g_test_add_func (
        "/ingestion/delivery-materializer/memberships-moved-reapply",
        test_memberships_moved_reapply_is_idempotent);
    g_test_add_func (
        "/ingestion/delivery-materializer/memberships-copied-reapply-tombstone",
        test_memberships_copied_reapply_after_later_tombstone);
    g_test_add_func (
        "/ingestion/delivery-materializer/memberships-copied-reapply-mismatch",
        test_memberships_copied_reapply_mismatch_is_invalid_data);
    g_test_add_func (
        "/ingestion/delivery-materializer/memberships-copied-invalid",
        test_memberships_copied_invalid_targets_fail_invalid_data);
    g_test_add_func (
        "/ingestion/delivery-materializer/memberships-copied-uid-collision",
        test_memberships_copied_destination_uid_collision_is_invalid_data);
    g_test_add_func (
        "/ingestion/delivery-materializer/message-appended",
        test_message_appended_adds_destination_membership);
    g_test_add_func (
        "/ingestion/delivery-materializer/message-appended-inbox-created",
        test_message_appended_creates_unmaterialized_inbox);
    g_test_add_func (
        "/ingestion/delivery-materializer/message-appended-reapply",
        test_message_appended_reapply_is_idempotent);
    g_test_add_func (
        "/ingestion/delivery-materializer/message-appended-reapply-tombstone",
        test_message_appended_reapply_after_later_tombstone);
    g_test_add_func (
        "/ingestion/delivery-materializer/message-appended-reapply-mismatch",
        test_message_appended_reapply_mismatch_is_invalid_data);
    g_test_add_func (
        "/ingestion/delivery-materializer/message-appended-invalid",
        test_message_appended_missing_mailbox_fails_invalid_data);
    g_test_add_func (
        "/ingestion/delivery-materializer/message-appended-wrong-uidvalidity",
        test_message_appended_wrong_uidvalidity_fails_invalid_data);
    g_test_add_func ("/ingestion/delivery-materializer/fact-mutation",
        test_fact_mutation_insert_retract_reinsert);
    g_test_add_func ("/ingestion/delivery-materializer/fact-mutation-suffix",
        test_fact_mutation_suffix_reapply_is_idempotent);
    g_test_add_func ("/ingestion/delivery-materializer/fact-mutation-escaping",
        test_fact_mutation_escapes_arguments_and_tolerates_unknown_message);
    g_test_add_func ("/ingestion/delivery-materializer/fact-mutation-invalid",
        test_fact_mutation_without_scope_is_invalid_data);
    g_test_add_func (
        "/ingestion/delivery-materializer/fact-mutation-without-checkpoint",
        test_fact_mutation_without_checkpoint_keeps_checkpoint);
    g_test_add_func ("/ingestion/delivery-materializer/facts-extracted",
        test_facts_extracted_materializes_facts_and_marker);
    g_test_add_func (
        "/ingestion/delivery-materializer/facts-extracted-without-checkpoint",
        test_facts_extracted_without_checkpoint_keeps_checkpoint);
    g_test_add_func ("/ingestion/delivery-materializer/mailbox-identity/"
        "first-wins", test_mailbox_identity_first_wins);
    g_test_add_func ("/ingestion/delivery-materializer/mailbox-identity/"
        "guid-clash-rolls-back", test_mailbox_identity_guid_clash_rolls_back);
    g_test_add_func ("/ingestion/delivery-materializer/mailbox-identity/"
        "without-checkpoint-keeps-checkpoint",
        test_mailbox_identity_without_checkpoint_keeps_checkpoint);
    g_test_add_func ("/ingestion/delivery-materializer/mailbox-identity/"
        "rejects-invalid-payload",
        test_mailbox_identity_rejects_invalid_payload);
    g_test_add_func ("/ingestion/delivery-materializer/membership-change",
        test_membership_change_restores_uid_state);
    g_test_add_func (
        "/ingestion/delivery-materializer/membership-change-conflicts",
        test_membership_change_conflicts_are_invalid_data);

    return g_test_run ();
}
