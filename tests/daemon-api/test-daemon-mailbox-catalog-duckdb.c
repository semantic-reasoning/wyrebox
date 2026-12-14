#include "wyrebox-daemon-mailbox-catalog-duckdb.h"
#include "wyrebox-schema-metadata-store.h"
#include "wyrebox-schema-migration.h"

#include <duckdb.h>
#include <gio/gio.h>
#include <glib/gstdio.h>

#define GUID(suffix) "01890a5d-ac96-7000-8000-0000000000" suffix

static void
duckdb_connection_clear (duckdb_connection *connection)
{
    duckdb_disconnect (connection);
}

/* *INDENT-OFF* */
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (duckdb_connection, duckdb_connection_clear)
/* *INDENT-ON* */

static void
duckdb_database_clear (duckdb_database *database)
{
    duckdb_close (database);
}

/* *INDENT-OFF* */
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (duckdb_database, duckdb_database_clear)
/* *INDENT-ON* */

static void
exec_sql (duckdb_connection connection, const gchar *sql)
{
    duckdb_result result = { 0 };
    duckdb_state state = duckdb_query (connection, sql, &result);

    if (state != DuckDBSuccess)
        g_error ("duckdb query failed: %s", duckdb_result_error (&result));

    duckdb_destroy_result (&result);
}

static gchar *
create_temp_catalog_path (void)
{
    gint fd = -1;
    gchar *path = NULL;

    fd = g_file_open_tmp ("wyrebox-mailbox-catalog-XXXXXX.duckdb", &path, NULL);
    g_assert_cmpint (fd, >=, 0);
    g_assert_nonnull (path);

    g_assert_true (g_close (fd, NULL));
    (void)g_remove (path);
    return path;
}

static void
bootstrap_catalog (const gchar *path)
{
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;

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
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MAILBOX_IDENTITIES,
            12, wyrebox_schema_migration_get_current_schema_version (),
            &error));
    g_assert_no_error (error);
}

static void
seed_catalog (const gchar *path)
{
    g_auto (duckdb_database) database = NULL;
    g_auto (duckdb_connection) connection = NULL;

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);

    exec_sql (connection,
        "INSERT INTO accounts (account_id) VALUES ('account-1'), "
        "('account-2');");
    exec_sql (connection,
        "INSERT INTO messages (message_id, account_id, object_id, "
        "journal_offset, journal_sequence) VALUES "
        "('msg-1', 'account-1', 'obj-1', 1, 1),"
        "('msg-2', 'account-1', 'obj-2', 2, 2),"
        "('msg-hidden', 'account-1', 'obj-hidden', 3, 3),"
        "('msg-view', 'account-1', 'obj-view', 4, 4),"
        "('msg-other', 'account-2', 'obj-other', 5, 5),"
        "('msg-sql', 'account-1', 'obj-sql', 6, 6),"
        "('msg-view-sql', 'account-1', 'obj-view-sql', 7, 7);");
    exec_sql (connection,
        "INSERT INTO mailboxes (mailbox_id, account_id, imap_name, "
        "is_selectable, is_visible) VALUES "
        "('mb-inbox', 'account-1', 'INBOX', TRUE, TRUE),"
        "('mb-projects', 'account-1', 'Projects', FALSE, TRUE),"
        "('mb-project-alpha', 'account-1', 'Projects/Alpha', TRUE, TRUE),"
        "('mb-projectsx', 'account-1', 'ProjectsX', TRUE, TRUE),"
        "('mb-hidden', 'account-1', 'Hidden', TRUE, FALSE),"
        "('mb-other', 'account-2', 'Other Account', TRUE, TRUE),"
        "('mb-conflict', 'account-1', 'Shared', TRUE, TRUE),"
        "('mb''; DROP TABLE mailboxes; --', 'account-1', "
        "'Name''; DROP TABLE derived_views; --', TRUE, TRUE);");
    exec_sql (connection,
        "INSERT INTO derived_views (view_id, account_id, imap_name, "
        "definition_ref, is_selectable, is_visible) VALUES "
        "('view-important', 'account-1', 'Important', 'rule:important', TRUE, "
        "TRUE),"
        "('view-containers', 'account-1', 'Views', 'rule:containers', FALSE, "
        "TRUE),"
        "('view-hidden', 'account-1', 'Hidden View', 'rule:hidden', TRUE, "
        "FALSE),"
        "('view-other', 'account-2', 'Other View', 'rule:other', TRUE, TRUE),"
        "('view-conflict', 'account-1', 'Shared', 'rule:shared', TRUE, TRUE),"
        "('view''; DROP TABLE mailboxes; --', 'account-1', "
        "'View''; DROP TABLE derived_views; --', 'rule:sql', TRUE, TRUE);");
    exec_sql (connection,
        "INSERT INTO mailbox_uid_state (account_id, namespace_kind, "
        "namespace_id, uidnext, uidvalidity) VALUES "
        "('account-1', 'mailbox', 'mb-inbox', 4, 11),"
        "('account-1', 'mailbox', 'mb-projects', 1, 16),"
        "('account-1', 'mailbox', 'mb-project-alpha', 2, 17),"
        "('account-1', 'mailbox', 'mb-projectsx', 2, 18),"
        "('account-1', 'mailbox', 'mb-hidden', 2, 12),"
        "('account-2', 'mailbox', 'mb-other', 2, 13),"
        "('account-1', 'mailbox', 'mb-conflict', 2, 14),"
        "('account-1', 'mailbox', 'mb''; DROP TABLE mailboxes; --', 2, 15),"
        "('account-1', 'derived_view', 'view-important', 3, 21),"
        "('account-1', 'derived_view', 'view-containers', 1, 26),"
        "('account-1', 'derived_view', 'view-hidden', 2, 22),"
        "('account-2', 'derived_view', 'view-other', 2, 23),"
        "('account-1', 'derived_view', 'view-conflict', 2, 24),"
        "('account-1', 'derived_view', "
        "'view''; DROP TABLE mailboxes; --', 2, 25);");
    exec_sql (connection,
        "INSERT INTO mailbox_memberships (membership_id, account_id, "
        "mailbox_id, message_id, uid, internal_date_unix_us, journal_offset, "
        "journal_sequence, is_visible) VALUES "
        "('mm-1', 'account-1', 'mb-inbox', 'msg-1', 1, 1, 1, 1, TRUE),"
        "('mm-2', 'account-1', 'mb-inbox', 'msg-2', 2, 2, 2, 2, TRUE),"
        "('mm-hidden', 'account-1', 'mb-inbox', 'msg-hidden', 3, 3, 3, 3, "
        "FALSE),"
        "('mm-project-alpha', 'account-1', 'mb-project-alpha', 'msg-view', 1, "
        "4, 4, 4, TRUE),"
        "('mm-projectsx', 'account-1', 'mb-projectsx', 'msg-view', 1, "
        "4, 4, 4, TRUE),"
        "('mm-other', 'account-2', 'mb-other', 'msg-other', 1, 4, 4, 4, TRUE),"
        "('mm-sql', 'account-1', 'mb''; DROP TABLE mailboxes; --', "
        "'msg-sql', 1, 5, 5, 5, TRUE);");
    exec_sql (connection,
        "INSERT INTO derived_view_memberships (membership_id, account_id, "
        "view_id, message_id, uid, is_visible, rule_version_hash, "
        "materialized_at_unix_us) VALUES "
        "('dvm-1', 'account-1', 'view-important', 'msg-1', 1, TRUE, "
        "'hash-1', 1),"
        "('dvm-hidden', 'account-1', 'view-important', 'msg-hidden', 2, FALSE, "
        "'hash-1', 2),"
        "('dvm-other', 'account-2', 'view-other', 'msg-other', 1, TRUE, "
        "'hash-2', 3),"
        "('dvm-sql', 'account-1', 'view''; DROP TABLE mailboxes; --', "
        "'msg-view-sql', 1, TRUE, 'hash-3', 4);");
    exec_sql (connection,
        "INSERT INTO mailbox_identities (account_id, namespace_kind, "
        "namespace_id, mailbox_guid, journal_offset, journal_sequence) VALUES "
        "('account-1', 'mailbox', 'mb-inbox', '" GUID ("01") "', 101, 101),"
        "('account-1', 'mailbox', 'mb-projects', '" GUID ("02") "', 102, 102),"
        "('account-1', 'mailbox', 'mb-project-alpha', '" GUID ("03")
        "', 103, 103),"
        "('account-1', 'mailbox', 'mb-projectsx', '" GUID ("04") "', 104, 104),"
        "('account-1', 'mailbox', 'mb-hidden', '" GUID ("05") "', 105, 105),"
        "('account-2', 'mailbox', 'mb-other', '" GUID ("06") "', 106, 106),"
        "('account-1', 'mailbox', 'mb-conflict', '" GUID ("07") "', 107, 107),"
        "('account-1', 'mailbox', 'mb''; DROP TABLE mailboxes; --', '"
        GUID ("08") "', 108, 108),"
        "('account-1', 'derived_view', 'view-important', '" GUID ("11")
        "', 111, 111),"
        "('account-1', 'derived_view', 'view-containers', '" GUID ("12")
        "', 112, 112),"
        "('account-1', 'derived_view', 'view-hidden', '" GUID ("13")
        "', 113, 113),"
        "('account-2', 'derived_view', 'view-other', '" GUID ("14")
        "', 114, 114),"
        "('account-1', 'derived_view', 'view-conflict', '" GUID ("15")
        "', 115, 115),"
        "('account-1', 'derived_view', 'view''; DROP TABLE mailboxes; --', '"
        GUID ("16") "', 116, 116);");
}

/* A seeded catalog, changed by @extra_sql before the daemon opens it. */
static gchar *
prepare_catalog (const gchar *extra_sql)
{
    gchar *path = create_temp_catalog_path ();

    bootstrap_catalog (path);
    seed_catalog (path);
    if (extra_sql != NULL) {
        g_auto (duckdb_database) database = NULL;
        g_auto (duckdb_connection) connection = NULL;

        g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
        g_assert_cmpint (duckdb_connect (database, &connection), ==,
            DuckDBSuccess);
        exec_sql (connection, extra_sql);
    }

    return path;
}

static guint64
count_identity_rows (const gchar *path)
{
    g_auto (duckdb_database) database = NULL;
    g_auto (duckdb_connection) connection = NULL;
    duckdb_result result = { 0 };
    guint64 count = 0;

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_query (connection,
        "SELECT count(*) FROM mailbox_identities;", &result), ==,
        DuckDBSuccess);
    count = (guint64)duckdb_value_int64 (&result, 0, 0);
    duckdb_destroy_result (&result);
    return count;
}

static const WyreboxDaemonMailboxListEntry *
find_entry (const WyreboxDaemonMailboxListResult *result, const gchar *name)
{
    for (guint i = 0;
        i < wyrebox_daemon_mailbox_list_result_get_n_entries (result); i++) {
        const WyreboxDaemonMailboxListEntry *entry =
            wyrebox_daemon_mailbox_list_result_get_entry (result, i);

        if (g_strcmp0 (entry->mailbox_name, name) == 0)
            return entry;
    }

    return NULL;
}

static guint
count_entries_named (const WyreboxDaemonMailboxListResult *result,
    const gchar *name)
{
    guint count = 0;

    for (guint i = 0;
        i < wyrebox_daemon_mailbox_list_result_get_n_entries (result); i++) {
        const WyreboxDaemonMailboxListEntry *entry =
            wyrebox_daemon_mailbox_list_result_get_entry (result, i);

        if (g_strcmp0 (entry->mailbox_name, name) == 0)
            count++;
    }

    return count;
}

static void
assert_select (WyreboxDaemonMailboxCatalogDuckDB *catalog,
    const gchar *mailbox_id,
    const gchar *mailbox_name,
    WyreboxDaemonMailboxListEntryKind expected_kind,
    const gchar *expected_id,
    const gchar *expected_name,
    const gchar *expected_guid,
    guint32 expected_uid_validity,
    guint32 expected_uid_next, guint32 expected_message_count)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMailboxSelectRequest) request = { 0 };
    g_auto (WyreboxDaemonMailboxSelectResult) result = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_select_request_init (&request,
        "account-1", mailbox_id, mailbox_name, &error));
    g_assert_no_error (error);

    g_assert_true (wyrebox_daemon_mailbox_catalog_duckdb_select (NULL, &request,
        &result, catalog, &error));
    g_assert_no_error (error);
    g_assert_cmpint (result.kind, ==, expected_kind);
    g_assert_cmpstr (result.mailbox_id, ==, expected_id);
    g_assert_cmpstr (result.mailbox_name, ==, expected_name);
    g_assert_cmpstr (result.mailbox_guid, ==, expected_guid);
    g_assert_cmpuint (result.uid_validity, ==, expected_uid_validity);
    g_assert_cmpuint (result.uid_next, ==, expected_uid_next);
    g_assert_cmpuint (result.message_count, ==, expected_message_count);
}

static void
assert_select_not_found (WyreboxDaemonMailboxCatalogDuckDB *catalog,
    const gchar *account_id, const gchar *mailbox_id, const gchar *mailbox_name)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMailboxSelectRequest) request = { 0 };
    g_auto (WyreboxDaemonMailboxSelectResult) result = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_select_request_init (&request,
        account_id, mailbox_id, mailbox_name, &error));
    g_assert_no_error (error);

    g_assert_false (wyrebox_daemon_mailbox_catalog_duckdb_select (NULL,
        &request,
        &result, catalog, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
}

static void
assert_select_conflict (WyreboxDaemonMailboxCatalogDuckDB *catalog,
    const gchar *account_id, const gchar *mailbox_id, const gchar *mailbox_name)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMailboxSelectRequest) request = { 0 };
    g_auto (WyreboxDaemonMailboxSelectResult) result = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_select_request_init (&request,
        account_id, mailbox_id, mailbox_name, &error));
    g_assert_no_error (error);

    g_assert_false (wyrebox_daemon_mailbox_catalog_duckdb_select (NULL,
        &request,
        &result, catalog, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_EXISTS);
}

static void
assert_select_error (WyreboxDaemonMailboxCatalogDuckDB *catalog,
    const gchar *mailbox_id, const gchar *mailbox_name, gint expected_code)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMailboxSelectRequest) request = { 0 };
    g_auto (WyreboxDaemonMailboxSelectResult) result = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_select_request_init (&request,
        "account-1", mailbox_id, mailbox_name, &error));
    g_assert_no_error (error);

    g_assert_false (wyrebox_daemon_mailbox_catalog_duckdb_select (NULL,
        &request, &result, catalog, &error));
    g_assert_error (error, G_IO_ERROR, expected_code);
    g_assert_null (result.mailbox_id);
}

static void
assert_list_error (WyreboxDaemonMailboxCatalogDuckDB *catalog,
    const gchar *namespace_prefix, gint expected_code)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMailboxListRequest) request = { 0 };
    g_auto (WyreboxDaemonMailboxListResult) result = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_list_request_init (&request,
        "account-1", namespace_prefix, &error));
    g_assert_no_error (error);

    g_assert_false (wyrebox_daemon_mailbox_catalog_duckdb_list (NULL,
        &request, &result, catalog, &error));
    g_assert_error (error, G_IO_ERROR, expected_code);
    g_assert_null (result.entries);
}

static void
test_list_and_select_from_duckdb_catalog (void)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *path = NULL;
    g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) catalog = NULL;
    g_auto (WyreboxDaemonMailboxListRequest) list_request = { 0 };
    g_auto (WyreboxDaemonMailboxListResult) list_result = { 0 };
    g_auto (WyreboxDaemonMailboxListRequest) prefixed_list_request = { 0 };
    g_auto (WyreboxDaemonMailboxListResult) prefixed_list_result = { 0 };
    const WyreboxDaemonMailboxListEntry *entry = NULL;

    path = create_temp_catalog_path ();
    bootstrap_catalog (path);
    seed_catalog (path);

    catalog = wyrebox_daemon_mailbox_catalog_duckdb_new (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (catalog);

    g_assert_true (wyrebox_daemon_mailbox_list_request_init (&list_request,
        "account-1", "", &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_mailbox_catalog_duckdb_list (NULL,
        &list_request, &list_result, catalog, &error));
    g_assert_no_error (error);

    g_assert_cmpuint (wyrebox_daemon_mailbox_list_result_get_n_entries
            (&list_result), ==, 9);

    entry = find_entry (&list_result, "INBOX");
    g_assert_nonnull (entry);
    g_assert_cmpint (entry->kind, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY);
    g_assert_cmpstr (entry->mailbox_id, ==, "mb-inbox");
    g_assert_cmpstr (entry->mailbox_guid, ==, GUID ("01"));
    g_assert_cmpstr (entry->hierarchy_delimiter, ==, "/");
    g_assert_null (entry->special_use);
    g_assert_true (entry->is_selectable);
    g_assert_cmpint (entry->child_state, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_CHILD_STATE_HAS_NO_CHILDREN);

    entry = find_entry (&list_result, "Projects");
    g_assert_nonnull (entry);
    g_assert_cmpint (entry->kind, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY);
    g_assert_cmpstr (entry->mailbox_id, ==, "mb-projects");
    g_assert_cmpstr (entry->mailbox_guid, ==, GUID ("02"));
    g_assert_false (entry->is_selectable);
    g_assert_cmpint (entry->child_state, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_CHILD_STATE_HAS_CHILDREN);

    entry = find_entry (&list_result, "Projects/Alpha");
    g_assert_nonnull (entry);
    g_assert_cmpint (entry->kind, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY);
    g_assert_cmpstr (entry->mailbox_id, ==, "mb-project-alpha");
    g_assert_true (entry->is_selectable);
    g_assert_cmpint (entry->child_state, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_CHILD_STATE_HAS_NO_CHILDREN);

    entry = find_entry (&list_result, "ProjectsX");
    g_assert_nonnull (entry);
    g_assert_cmpstr (entry->mailbox_id, ==, "mb-projectsx");
    g_assert_cmpint (entry->child_state, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_CHILD_STATE_HAS_NO_CHILDREN);

    entry = find_entry (&list_result, "Important");
    g_assert_nonnull (entry);
    g_assert_cmpint (entry->kind, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL);
    g_assert_cmpstr (entry->mailbox_id, ==, "view-important");
    g_assert_cmpstr (entry->mailbox_guid, ==, GUID ("11"));
    g_assert_true (entry->is_selectable);

    entry = find_entry (&list_result, "Views");
    g_assert_nonnull (entry);
    g_assert_cmpint (entry->kind, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL);
    g_assert_cmpstr (entry->mailbox_id, ==, "view-containers");
    g_assert_cmpstr (entry->mailbox_guid, ==, GUID ("12"));
    g_assert_false (entry->is_selectable);
    g_assert_cmpint (entry->child_state, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_CHILD_STATE_HAS_NO_CHILDREN);

    g_assert_cmpuint (count_entries_named (&list_result, "Shared"), ==, 1);
    entry = find_entry (&list_result, "Shared");
    g_assert_nonnull (entry);
    g_assert_cmpint (entry->kind, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY);
    g_assert_cmpstr (entry->mailbox_id, ==, "mb-conflict");
    g_assert_cmpstr (entry->mailbox_guid, ==, GUID ("07"));
    g_assert_true (entry->is_selectable);

    g_assert_null (find_entry (&list_result, "Hidden"));
    g_assert_null (find_entry (&list_result, "Hidden View"));
    g_assert_null (find_entry (&list_result, "Other Account"));
    g_assert_null (find_entry (&list_result, "Other View"));

    g_assert_true (wyrebox_daemon_mailbox_list_request_init
            (&prefixed_list_request, "account-1", "Projects", &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_mailbox_catalog_duckdb_list (NULL,
        &prefixed_list_request, &prefixed_list_result, catalog, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (wyrebox_daemon_mailbox_list_result_get_n_entries
            (&prefixed_list_result), ==, 2);
    g_assert_nonnull (find_entry (&prefixed_list_result, "Projects"));
    g_assert_nonnull (find_entry (&prefixed_list_result, "Projects/Alpha"));
    g_assert_null (find_entry (&prefixed_list_result, "ProjectsX"));
    g_assert_null (find_entry (&prefixed_list_result, "INBOX"));
    g_assert_null (find_entry (&prefixed_list_result, "Important"));

    assert_select (catalog, NULL, "INBOX",
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY, "mb-inbox", "INBOX",
        GUID ("01"), 11, 4,
        2);
    assert_select (catalog, "mb-inbox", NULL,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY, "mb-inbox", "INBOX",
        GUID ("01"), 11, 4,
        2);
    assert_select (catalog, NULL, "Important",
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL, "view-important",
        "Important", GUID ("11"), 21, 3, 1);
    assert_select (catalog, "view-important", NULL,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL, "view-important",
        "Important", GUID ("11"), 21, 3, 1);
    assert_select (catalog, "mb'; DROP TABLE mailboxes; --", NULL,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
        "mb'; DROP TABLE mailboxes; --", "Name'; DROP TABLE derived_views; --",
        GUID ("08"), 15, 2, 1);
    assert_select (catalog, NULL, "View'; DROP TABLE derived_views; --",
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL,
        "view'; DROP TABLE mailboxes; --",
        "View'; DROP TABLE derived_views; --", GUID ("16"), 25, 2,
        1);
    assert_select (catalog, NULL, "Shared",
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY, "mb-conflict", "Shared",
        GUID ("07"), 14, 2, 0);
    assert_select (catalog, "view-conflict", NULL,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL, "view-conflict", "Shared",
        GUID ("15"), 24, 2, 0);

    assert_select_not_found (catalog, "account-1", "mb-hidden", NULL);
    assert_select_not_found (catalog, "account-1", NULL, "Hidden");
    assert_select_conflict (catalog, "account-1", "mb-projects", NULL);
    assert_select_conflict (catalog, "account-1", NULL, "Projects");
    assert_select_conflict (catalog, "account-1", "view-containers", NULL);
    assert_select_conflict (catalog, "account-1", NULL, "Views");
    assert_select_not_found (catalog, "account-1", "view-hidden", NULL);
    assert_select_not_found (catalog, "account-1", NULL, "Hidden View");
    assert_select_not_found (catalog, "account-1", "mb-other", NULL);
    assert_select_not_found (catalog, "account-1", NULL, "Other Account");

    (void)g_remove (path);
}

static void
test_name_conflict_prefers_ordinary_and_keeps_view_id (void)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *path = NULL;
    g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) catalog = NULL;

    path = create_temp_catalog_path ();
    bootstrap_catalog (path);
    seed_catalog (path);

    catalog = wyrebox_daemon_mailbox_catalog_duckdb_new (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (catalog);

    assert_select (catalog, NULL, "Shared",
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY, "mb-conflict", "Shared",
        GUID ("07"), 14, 2, 0);
    assert_select (catalog, "view-conflict", NULL,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL, "view-conflict", "Shared",
        GUID ("15"), 24, 2, 0);

    (void)g_remove (path);
}

static void
test_missing_mailbox_identity_is_busy (void)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *path = prepare_catalog (
        "DELETE FROM mailbox_identities WHERE namespace_id = 'mb-inbox';");
    g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) catalog = NULL;
    g_auto (WyreboxDaemonMailboxListRequest) request = { 0 };
    g_auto (WyreboxDaemonMailboxListResult) result = { 0 };

    catalog = wyrebox_daemon_mailbox_catalog_duckdb_new (path, &error);
    g_assert_no_error (error);

    assert_select_error (catalog, NULL, "INBOX", G_IO_ERROR_BUSY);
    assert_select_error (catalog, "mb-inbox", NULL, G_IO_ERROR_BUSY);
    /* LIST fails as a whole rather than omitting the entry. */
    assert_list_error (catalog, "", G_IO_ERROR_BUSY);
    assert_list_error (catalog, "INBOX", G_IO_ERROR_BUSY);

    /* A LIST whose prefix excludes INBOX does not need its identity. */
    g_assert_true (wyrebox_daemon_mailbox_list_request_init (&request,
        "account-1", "Projects", &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_mailbox_catalog_duckdb_list (NULL,
        &request, &result, catalog, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (wyrebox_daemon_mailbox_list_result_get_n_entries
            (&result), ==, 2);
    g_assert_cmpstr (find_entry (&result, "Projects")->mailbox_guid, ==,
        GUID ("02"));
    g_assert_cmpstr (find_entry (&result, "Projects/Alpha")->mailbox_guid, ==,
        GUID ("03"));
    assert_select (catalog, NULL, "Important",
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL, "view-important",
        "Important", GUID ("11"), 21, 3, 1);

    /* Reads never mint or adopt an identity. */
    g_clear_pointer (&catalog, wyrebox_daemon_mailbox_catalog_duckdb_free);
    g_assert_cmpuint (count_identity_rows (path), ==, 13);
    (void)g_remove (path);
}

static void
test_missing_view_identity_is_busy (void)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *path = prepare_catalog (
        "DELETE FROM mailbox_identities WHERE namespace_id = 'view-important';");
    g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) catalog = NULL;

    catalog = wyrebox_daemon_mailbox_catalog_duckdb_new (path, &error);
    g_assert_no_error (error);

    assert_select_error (catalog, NULL, "Important", G_IO_ERROR_BUSY);
    assert_select_error (catalog, "view-important", NULL, G_IO_ERROR_BUSY);
    assert_list_error (catalog, "", G_IO_ERROR_BUSY);
    assert_select (catalog, NULL, "INBOX",
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY, "mb-inbox", "INBOX",
        GUID ("01"), 11, 4, 2);

    g_clear_pointer (&catalog, wyrebox_daemon_mailbox_catalog_duckdb_free);
    g_assert_cmpuint (count_identity_rows (path), ==, 13);
    (void)g_remove (path);
}

/* Only entries LIST returns need an identity: hidden and shadowed ones not. */
static void
test_unlisted_entries_need_no_identity (void)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *path = prepare_catalog (
        "DELETE FROM mailbox_identities WHERE namespace_id IN "
        "('mb-hidden', 'view-hidden', 'view-conflict');");
    g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) catalog = NULL;
    g_auto (WyreboxDaemonMailboxListRequest) request = { 0 };
    g_auto (WyreboxDaemonMailboxListResult) result = { 0 };

    catalog = wyrebox_daemon_mailbox_catalog_duckdb_new (path, &error);
    g_assert_no_error (error);

    g_assert_true (wyrebox_daemon_mailbox_list_request_init (&request,
        "account-1", "", &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_mailbox_catalog_duckdb_list (NULL,
        &request, &result, catalog, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (wyrebox_daemon_mailbox_list_result_get_n_entries
            (&result), ==, 9);
    g_assert_cmpstr (find_entry (&result, "Shared")->mailbox_guid, ==,
        GUID ("07"));

    /* The shadowed view is still selectable by id, and needs one there. */
    assert_select_error (catalog, "view-conflict", NULL, G_IO_ERROR_BUSY);

    (void)g_remove (path);
}

/* not-found, ambiguous and not-selectable are reported before identity. */
static void
test_identity_checked_after_selector_errors (void)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *path = prepare_catalog (
        "DELETE FROM mailbox_identities WHERE namespace_id IN "
        "('mb-projects', 'view-containers', 'mb-hidden');"
        "INSERT INTO mailboxes (mailbox_id, account_id, imap_name, "
        "is_selectable, is_visible) VALUES "
        "('dup', 'account-1', 'Dup Mailbox', TRUE, TRUE);"
        "INSERT INTO derived_views (view_id, account_id, imap_name, "
        "definition_ref, is_selectable, is_visible) VALUES "
        "('dup', 'account-1', 'Dup View', 'rule:dup', TRUE, TRUE);"
        "INSERT INTO mailbox_uid_state (account_id, namespace_kind, "
        "namespace_id, uidnext, uidvalidity) VALUES "
        "('account-1', 'mailbox', 'dup', 1, 31),"
        "('account-1', 'derived_view', 'dup', 1, 32);");
    g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) catalog = NULL;

    catalog = wyrebox_daemon_mailbox_catalog_duckdb_new (path, &error);
    g_assert_no_error (error);

    assert_select_error (catalog, "dup", NULL, G_IO_ERROR_EXISTS);
    assert_select_error (catalog, "mb-projects", NULL, G_IO_ERROR_EXISTS);
    assert_select_error (catalog, NULL, "Projects", G_IO_ERROR_EXISTS);
    assert_select_error (catalog, "view-containers", NULL, G_IO_ERROR_EXISTS);
    assert_select_error (catalog, "mb-hidden", NULL, G_IO_ERROR_NOT_FOUND);
    assert_select_error (catalog, NULL, "Hidden", G_IO_ERROR_NOT_FOUND);

    (void)g_remove (path);
}

/* An identity row only counts for its own account and namespace kind. */
static void
test_identity_must_match_account_and_kind (void)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *path = prepare_catalog (
        "DELETE FROM mailbox_identities WHERE namespace_id IN "
        "('mb-inbox', 'view-important');"
        "INSERT INTO mailbox_identities (account_id, namespace_kind, "
        "namespace_id, mailbox_guid, journal_offset, journal_sequence) VALUES "
        "('account-1', 'mailbox', 'view-important', '" GUID ("21")
        "', 121, 121),"
        "('account-1', 'derived_view', 'mb-inbox', '" GUID ("22")
        "', 122, 122),"
        "('account-2', 'mailbox', 'mb-inbox', '" GUID ("23") "', 123, 123);");
    g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) catalog = NULL;

    catalog = wyrebox_daemon_mailbox_catalog_duckdb_new (path, &error);
    g_assert_no_error (error);

    assert_select_error (catalog, "view-important", NULL, G_IO_ERROR_BUSY);
    assert_select_error (catalog, NULL, "INBOX", G_IO_ERROR_BUSY);
    assert_list_error (catalog, "Important", G_IO_ERROR_BUSY);
    assert_list_error (catalog, "INBOX", G_IO_ERROR_BUSY);

    (void)g_remove (path);
}

/* A stored GUID that is not canonical UUIDv7 text is corrupt state. */
static void
test_non_canonical_guid_is_invalid_data (void)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *path = prepare_catalog (
        "UPDATE mailbox_identities SET mailbox_guid = upper(mailbox_guid) "
        "WHERE namespace_id = 'mb-inbox';"
        "UPDATE mailbox_identities SET "
        "mailbox_guid = '01890a5d-ac96-4000-8000-000000000011' "
        "WHERE namespace_id = 'view-important';");
    g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) catalog = NULL;

    catalog = wyrebox_daemon_mailbox_catalog_duckdb_new (path, &error);
    g_assert_no_error (error);

    assert_select_error (catalog, NULL, "INBOX", G_IO_ERROR_INVALID_DATA);
    assert_select_error (catalog, "view-important", NULL,
        G_IO_ERROR_INVALID_DATA);
    assert_list_error (catalog, "INBOX", G_IO_ERROR_INVALID_DATA);
    assert_list_error (catalog, "Important", G_IO_ERROR_INVALID_DATA);
    assert_list_error (catalog, "", G_IO_ERROR_INVALID_DATA);

    (void)g_remove (path);
}

/*
 * Opens a catalog whose account-1 has one ordinary mailbox per name, with ids
 * mb-0, mb-1, ... and GUID suffixes 30, 31, ...
 */
static WyreboxDaemonMailboxCatalogDuckDB *
open_catalog_with_mailboxes (const gchar *path, const gchar *const *names)
{
    g_autoptr (GError) error = NULL;
    g_auto (duckdb_database) database = NULL;
    g_auto (duckdb_connection) connection = NULL;
    WyreboxDaemonMailboxCatalogDuckDB *catalog = NULL;

    bootstrap_catalog (path);
    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    exec_sql (connection, "INSERT INTO accounts (account_id) VALUES "
        "('account-1');");
    for (guint i = 0; names[i] != NULL; i++) {
        g_autofree gchar *sql = g_strdup_printf (
            "INSERT INTO mailboxes (mailbox_id, account_id, imap_name, "
            "is_selectable, is_visible) VALUES "
            "('mb-%u', 'account-1', '%s', TRUE, TRUE);"
            "INSERT INTO mailbox_uid_state (account_id, namespace_kind, "
            "namespace_id, uidnext, uidvalidity) VALUES "
            "('account-1', 'mailbox', 'mb-%u', 1, %u);"
            "INSERT INTO mailbox_identities (account_id, namespace_kind, "
            "namespace_id, mailbox_guid, journal_offset, journal_sequence) "
            "VALUES ('account-1', 'mailbox', 'mb-%u', "
            "'01890a5d-ac96-7000-8000-0000000000%u', %u, %u);",
            i, names[i], i, 30 + i, i, 30 + i, i + 1, i + 1);

        exec_sql (connection, sql);
    }
    duckdb_disconnect (&connection);
    duckdb_close (&database);

    catalog = wyrebox_daemon_mailbox_catalog_duckdb_new (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (catalog);
    return catalog;
}

/*
 * IMAP INBOX is case-insensitive (#323). An exact INBOX row wins; otherwise
 * the single row whose name equals INBOX ignoring ASCII case is selected.
 */
static void
test_select_inbox_ignores_ascii_case (void)
{
    const gchar *const only_variant[] = { "Inbox", NULL };
    const gchar *const exact_and_variant[] = { "Inbox", "INBOX", NULL };
    const gchar *const two_variants[] = { "Inbox", "inbox", NULL };
    /* DuckDB lower() folds U+0130 to 'i'; U+0131 stays distinct. */
    const gchar *const lookalikes[] = {
        "\xc4\xb0NBOX", "\xc4\xb1nbox", NULL
    };

    {
        g_autofree gchar *path = create_temp_catalog_path ();
        g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) catalog =
            open_catalog_with_mailboxes (path, only_variant);

        assert_select (catalog, NULL, "INBOX",
            WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY, "mb-0", "Inbox",
            GUID ("30"), 30, 1, 0);
        assert_select (catalog, NULL, "inbox",
            WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY, "mb-0", "Inbox",
            GUID ("30"), 30, 1, 0);
        (void)g_remove (path);
    }
    {
        g_autofree gchar *path = create_temp_catalog_path ();
        g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) catalog =
            open_catalog_with_mailboxes (path, exact_and_variant);

        assert_select (catalog, NULL, "INBOX",
            WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY, "mb-1", "INBOX",
            GUID ("31"), 31, 1, 0);
        assert_select (catalog, NULL, "inbox",
            WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY, "mb-1", "INBOX",
            GUID ("31"), 31, 1, 0);
        (void)g_remove (path);
    }
    {
        g_autofree gchar *path = create_temp_catalog_path ();
        g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) catalog =
            open_catalog_with_mailboxes (path, two_variants);

        assert_select_error (catalog, NULL, "INBOX", G_IO_ERROR_EXISTS);
        (void)g_remove (path);
    }
    {
        g_autofree gchar *path = create_temp_catalog_path ();
        g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) catalog =
            open_catalog_with_mailboxes (path, lookalikes);

        assert_select_error (catalog, NULL, "INBOX", G_IO_ERROR_NOT_FOUND);
        (void)g_remove (path);
    }
}

int
main (int argc, char **argv)
{
    g_test_init (&argc, &argv, NULL);

    g_test_add_func ("/wyrebox/daemon/mailbox-catalog-duckdb/list-select",
        test_list_and_select_from_duckdb_catalog);
    g_test_add_func ("/wyrebox/daemon/mailbox-catalog-duckdb/conflict",
        test_name_conflict_prefers_ordinary_and_keeps_view_id);
    g_test_add_func ("/wyrebox/daemon/mailbox-catalog-duckdb/"
        "missing-mailbox-identity-is-busy",
        test_missing_mailbox_identity_is_busy);
    g_test_add_func ("/wyrebox/daemon/mailbox-catalog-duckdb/"
        "missing-view-identity-is-busy",
        test_missing_view_identity_is_busy);
    g_test_add_func ("/wyrebox/daemon/mailbox-catalog-duckdb/"
        "unlisted-entries-need-no-identity",
        test_unlisted_entries_need_no_identity);
    g_test_add_func ("/wyrebox/daemon/mailbox-catalog-duckdb/"
        "identity-checked-after-selector-errors",
        test_identity_checked_after_selector_errors);
    g_test_add_func ("/wyrebox/daemon/mailbox-catalog-duckdb/"
        "identity-must-match-account-and-kind",
        test_identity_must_match_account_and_kind);
    g_test_add_func ("/wyrebox/daemon/mailbox-catalog-duckdb/"
        "non-canonical-guid-is-invalid-data",
        test_non_canonical_guid_is_invalid_data);
    g_test_add_func ("/wyrebox/daemon/mailbox-catalog-duckdb/"
        "select-inbox-ignores-ascii-case",
        test_select_inbox_ignores_ascii_case);

    return g_test_run ();
}
