/*
 * Copyright (C) 2026
 */

#include "wyrebox-schema-metadata-store.h"
#include "wyrebox-build-config.h"

#include <duckdb.h>
#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>

typedef struct
{
    const gchar *name;
    const gchar *type;
    gboolean not_null;
} TestDuckdbBootstrapColumn;

typedef char *TestDuckdbOwnedString;

static void
remove_directory_tree (const char *path)
{
    g_autoptr (GDir) dir = NULL;
    const char *entry = NULL;

    if (path == NULL)
        return;

    dir = g_dir_open (path, 0, NULL);
    if (dir == NULL) {
        (void)g_remove (path);
        return;
    }

    while ((entry = g_dir_read_name (dir)) != NULL) {
        g_autofree char *child = g_build_filename (path, entry, NULL);
        remove_directory_tree (child);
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
assert_bootstrap_table_schema (duckdb_connection connection,
    const gchar *table_name, const TestDuckdbBootstrapColumn *columns,
    gsize column_count)
{
    g_auto (duckdb_result) result = { 0 };
    g_autofree gchar *query = NULL;
    idx_t row_count = 0;

    query = g_strdup_printf ("PRAGMA table_info('%s');", table_name);
    g_assert_cmpint (duckdb_query (connection, query, &result), ==,
        DuckDBSuccess);
    g_assert_cmpint (duckdb_column_count (&result), ==, 6);
    g_assert_cmpuint (duckdb_row_count (&result), ==, column_count);

    row_count = duckdb_row_count (&result);
    for (idx_t row = 0; row < row_count; row++) {
        g_auto (TestDuckdbOwnedString) actual_name =
            duckdb_value_varchar (&result, 1, row);
        g_auto (TestDuckdbOwnedString) actual_type =
            duckdb_value_varchar (&result, 2, row);
        gboolean actual_not_null = duckdb_value_int64 (&result, 3, row);

        g_assert_cmpstr (actual_name, ==, columns[row].name);
        g_assert_cmpstr (actual_type, ==, columns[row].type);
        g_assert_cmpint (actual_not_null, ==, columns[row].not_null ? 1 : 0);
    }
}

static void
assert_bootstrap_catalog_schema (const gchar *path)
{
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;
    static const TestDuckdbBootstrapColumn accounts_columns[] = {
        {"account_id", "VARCHAR", TRUE},
    };
    static const TestDuckdbBootstrapColumn objects_columns[] = {
        {"object_id", "VARCHAR", TRUE},
        {"size_bytes", "UBIGINT", TRUE},
    };
    static const TestDuckdbBootstrapColumn messages_columns[] = {
        {"message_id", "VARCHAR", TRUE},
        {"account_id", "VARCHAR", TRUE},
        {"object_id", "VARCHAR", TRUE},
        {"journal_offset", "UBIGINT", TRUE},
        {"journal_sequence", "UBIGINT", TRUE},
    };
    static const TestDuckdbBootstrapColumn message_facts_columns[] = {
        {"fact_id", "VARCHAR", TRUE},
        {"account_id", "VARCHAR", TRUE},
        {"message_id", "VARCHAR", TRUE},
        {"object_id", "VARCHAR", TRUE},
        {"predicate", "VARCHAR", TRUE},
        {"args_json", "VARCHAR", TRUE},
        {"source", "VARCHAR", TRUE},
        {"confidence_ppm", "UBIGINT", TRUE},
        {"created_at_unix_us", "UBIGINT", TRUE},
        {"retracted_at_unix_us", "UBIGINT", TRUE},
        {"journal_offset", "UBIGINT", TRUE},
        {"journal_sequence", "UBIGINT", TRUE},
    };
    static const TestDuckdbBootstrapColumn mailboxes_columns[] = {
        {"mailbox_id", "VARCHAR", TRUE},
        {"account_id", "VARCHAR", TRUE},
        {"imap_name", "VARCHAR", TRUE},
        {"is_selectable", "BOOLEAN", TRUE},
        {"is_visible", "BOOLEAN", TRUE},
    };
    static const TestDuckdbBootstrapColumn mailbox_memberships_columns[] = {
        {"membership_id", "VARCHAR", TRUE},
        {"account_id", "VARCHAR", TRUE},
        {"mailbox_id", "VARCHAR", TRUE},
        {"message_id", "VARCHAR", TRUE},
        {"uid", "UBIGINT", TRUE},
        {"internal_date_unix_us", "UBIGINT", TRUE},
        {"journal_offset", "UBIGINT", TRUE},
        {"journal_sequence", "UBIGINT", TRUE},
        {"journal_item", "UBIGINT", TRUE},
        {"is_visible", "BOOLEAN", TRUE},
        {"expunged_journal_offset", "UBIGINT", FALSE},
        {"expunged_journal_sequence", "UBIGINT", FALSE},
    };
    static const TestDuckdbBootstrapColumn derived_views_columns[] = {
        {"view_id", "VARCHAR", TRUE},
        {"account_id", "VARCHAR", TRUE},
        {"imap_name", "VARCHAR", TRUE},
        {"definition_ref", "VARCHAR", TRUE},
        {"is_selectable", "BOOLEAN", TRUE},
        {"is_visible", "BOOLEAN", TRUE},
    };
    static const TestDuckdbBootstrapColumn derived_view_memberships_columns[] =
    {
        {"membership_id", "VARCHAR", TRUE},
        {"account_id", "VARCHAR", TRUE},
        {"view_id", "VARCHAR", TRUE},
        {"message_id", "VARCHAR", TRUE},
        {"uid", "UBIGINT", TRUE},
        {"is_visible", "BOOLEAN", TRUE},
        {"rule_version_hash", "VARCHAR", TRUE},
        {"materialized_at_unix_us", "UBIGINT", TRUE},
    };
    static const TestDuckdbBootstrapColumn mailbox_uid_state_columns[] = {
        {"account_id", "VARCHAR", TRUE},
        {"namespace_kind", "VARCHAR", TRUE},
        {"namespace_id", "VARCHAR", TRUE},
        {"uidnext", "UBIGINT", TRUE},
        {"uidvalidity", "UBIGINT", TRUE},
    };

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);

    assert_bootstrap_table_schema (connection, "accounts",
        accounts_columns, G_N_ELEMENTS (accounts_columns));
    assert_bootstrap_table_schema (connection, "objects",
        objects_columns, G_N_ELEMENTS (objects_columns));
    assert_bootstrap_table_schema (connection, "messages",
        messages_columns, G_N_ELEMENTS (messages_columns));
    assert_bootstrap_table_schema (connection, "message_facts",
        message_facts_columns, G_N_ELEMENTS (message_facts_columns));
    assert_bootstrap_table_schema (connection, "mailboxes",
        mailboxes_columns, G_N_ELEMENTS (mailboxes_columns));
    assert_bootstrap_table_schema (connection, "mailbox_memberships",
        mailbox_memberships_columns,
        G_N_ELEMENTS (mailbox_memberships_columns));
    assert_bootstrap_table_schema (connection, "derived_views",
        derived_views_columns, G_N_ELEMENTS (derived_views_columns));
    assert_bootstrap_table_schema (connection, "derived_view_memberships",
        derived_view_memberships_columns,
        G_N_ELEMENTS (derived_view_memberships_columns));
    assert_bootstrap_table_schema (connection, "mailbox_uid_state",
        mailbox_uid_state_columns, G_N_ELEMENTS (mailbox_uid_state_columns));

    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);
}

static void
assert_bootstrap_query_succeeds (duckdb_connection connection,
    const gchar *query)
{
    g_auto (duckdb_result) result = { 0 };

    g_assert_cmpint (duckdb_query (connection, query, &result), ==,
        DuckDBSuccess);
}

static void
assert_bootstrap_query_fails (duckdb_connection connection, const gchar *query)
{
    g_auto (duckdb_result) result = { 0 };

    g_assert_cmpint (duckdb_query (connection, query, &result), ==,
        DuckDBError);
}

static gboolean
duckdb_table_exists (duckdb_connection connection, const gchar *table_name)
{
    g_auto (duckdb_result) result = { 0 };
    g_autofree gchar *query = NULL;

    query = g_strdup_printf ("SELECT COUNT(*) FROM information_schema.tables "
            "WHERE table_name = '%s';", table_name);
    g_assert_cmpint (duckdb_query (connection, query, &result), ==,
        DuckDBSuccess);

    return duckdb_value_uint64 (&result, 0, 0) == 1;
}

static gboolean
duckdb_view_exists (duckdb_connection connection, const gchar *view_name)
{
    g_auto (duckdb_result) result = { 0 };
    g_autofree gchar *query = NULL;

    query = g_strdup_printf ("SELECT COUNT(*) FROM information_schema.views "
            "WHERE table_name = '%s';", view_name);
    g_assert_cmpint (duckdb_query (connection, query, &result), ==,
        DuckDBSuccess);

    return duckdb_value_uint64 (&result, 0, 0) == 1;
}

static gint64
query_int64 (duckdb_connection connection, const gchar *sql)
{
    g_auto (duckdb_result) result = { 0 };

    g_assert_cmpint (duckdb_query (connection, sql, &result), ==,
        DuckDBSuccess);
    g_assert_cmpuint (duckdb_column_count (&result), ==, 1);
    g_assert_cmpuint (duckdb_row_count (&result), ==, 1);
    g_assert_false (duckdb_value_is_null (&result, 0, 0));

    return (gint64)duckdb_value_int64 (&result, 0, 0);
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

static char *make_duckdb_path (char **out_root);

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
assert_object_reachability_row (duckdb_connection connection,
    const gchar *object_id, guint64 expected_message_reference_count,
    guint64 expected_visible_mailbox_membership_count,
    guint64 expected_visible_derived_view_membership_count,
    gboolean expected_gc_reachable, gboolean expected_gc_candidate)
{
    g_auto (duckdb_result) result = { 0 };
    g_autofree gchar *query = NULL;

    query =
        g_strdup_printf
        (
        "SELECT message_reference_count, visible_mailbox_membership_count, "
        "visible_derived_view_membership_count, is_gc_reachable, "
        "is_gc_candidate FROM object_reachability WHERE object_id = '%s';",
        object_id);
    g_assert_cmpint (duckdb_query (connection, query, &result), ==,
        DuckDBSuccess);
    g_assert_cmpuint (duckdb_column_count (&result), ==, 5);
    g_assert_cmpuint (duckdb_row_count (&result), ==, 1);

    g_assert_cmpuint (duckdb_value_uint64 (&result, 0, 0), ==,
        expected_message_reference_count);
    g_assert_cmpuint (duckdb_value_uint64 (&result, 1, 0), ==,
        expected_visible_mailbox_membership_count);
    g_assert_cmpuint (duckdb_value_uint64 (&result, 2, 0), ==,
        expected_visible_derived_view_membership_count);
    g_assert_cmpint (duckdb_value_boolean (&result, 3, 0) ? TRUE : FALSE, ==,
        expected_gc_reachable ? TRUE : FALSE);
    g_assert_cmpint (duckdb_value_boolean (&result, 4, 0) ? TRUE : FALSE, ==,
        expected_gc_candidate ? TRUE : FALSE);
}

static void
assert_object_reachability_view_schema (duckdb_connection connection)
{
    static const gchar *expected_names[] = {
        "object_id",
        "size_bytes",
        "message_reference_count",
        "visible_mailbox_membership_count",
        "visible_derived_view_membership_count",
        "is_gc_reachable",
        "is_gc_candidate",
    };
    static const gchar *expected_types[] = {
        "VARCHAR",
        "UBIGINT",
        "UBIGINT",
        "UBIGINT",
        "UBIGINT",
        "BOOLEAN",
        "BOOLEAN",
    };
    g_auto (duckdb_result) result = { 0 };
    g_autofree gchar *query = NULL;

    query = g_strdup_printf ("PRAGMA table_info('object_reachability');");
    g_assert_cmpint (duckdb_query (connection, query, &result), ==,
        DuckDBSuccess);
    g_assert_cmpuint (duckdb_column_count (&result), ==, 6);
    g_assert_cmpuint (duckdb_row_count (&result), ==,
        G_N_ELEMENTS (expected_names));

    for (idx_t row = 0; row < duckdb_row_count (&result); row++) {
        g_auto (TestDuckdbOwnedString) actual_name =
            duckdb_value_varchar (&result, 1, row);
        g_auto (TestDuckdbOwnedString) actual_type =
            duckdb_value_varchar (&result, 2, row);

        g_assert_cmpstr (actual_name, ==, expected_names[row]);
        g_assert_cmpstr (actual_type, ==, expected_types[row]);
    }
}

static void
assert_mailbox_membership_constraints (const gchar *path)
{
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);

    assert_bootstrap_query_succeeds (connection,
        "INSERT INTO mailbox_memberships ("
        "membership_id, account_id, mailbox_id, message_id, uid, "
        "internal_date_unix_us, journal_offset, journal_sequence, is_visible"
        ") VALUES ("
        "'membership-1', 'account-1', 'mailbox-1', 'message-1', 1, "
        "1000, 2000, 1, TRUE" ");");
    assert_bootstrap_query_succeeds (connection,
        "INSERT INTO mailbox_memberships ("
        "membership_id, account_id, mailbox_id, message_id, uid, "
        "internal_date_unix_us, journal_offset, journal_sequence, is_visible"
        ") VALUES ("
        "'membership-shared-journal-other-mailbox', 'account-1', 'mailbox-2', "
        "'message-2', 1, 1001, 2000, 1, TRUE" ");");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO mailbox_memberships ("
        "membership_id, account_id, mailbox_id, message_id, uid, "
        "internal_date_unix_us, journal_offset, journal_sequence, is_visible"
        ") VALUES ("
        "'membership-duplicate-journal-same-mailbox', 'account-1', "
        "'mailbox-2', 'message-3', 2, 1002, 2000, 1, TRUE" ");");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO mailbox_memberships ("
        "membership_id, account_id, mailbox_id, message_id, uid, "
        "internal_date_unix_us, journal_offset, journal_sequence, is_visible"
        ") VALUES ("
        "'membership-1', 'account-1', 'mailbox-3', 'message-4', 1, "
        "1003, 2001, 1, TRUE" ");");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO mailbox_memberships ("
        "membership_id, account_id, mailbox_id, message_id, uid, "
        "internal_date_unix_us, journal_offset, journal_sequence, is_visible"
        ") VALUES ("
        "'membership-uid-zero', 'account-1', 'mailbox-2', 'message-2', 0, "
        "1004, 2002, 1, TRUE" ");");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO mailbox_memberships ("
        "membership_id, account_id, mailbox_id, message_id, uid, "
        "internal_date_unix_us, journal_offset, journal_sequence, is_visible"
        ") VALUES ("
        "'membership-duplicate-uid', 'account-1', 'mailbox-1', 'message-2', 1, "
        "1005, 2003, 1, TRUE" ");");
    assert_bootstrap_query_succeeds (connection,
        "INSERT INTO mailbox_memberships ("
        "membership_id, account_id, mailbox_id, message_id, uid, "
        "internal_date_unix_us, journal_offset, journal_sequence, "
        "journal_item, is_visible"
        ") VALUES ("
        "'membership-multi-item', 'account-1', 'mailbox-2', 'message-5', 3, "
        "1006, 2000, 1, 1, TRUE" ");");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO mailbox_memberships ("
        "membership_id, account_id, mailbox_id, message_id, uid, "
        "internal_date_unix_us, journal_offset, journal_sequence, "
        "journal_item, is_visible"
        ") VALUES ("
        "'membership-duplicate-item', 'account-1', 'mailbox-2', 'message-6', "
        "4, 1007, 2000, 1, 1, TRUE" ");");

    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);
}

static void
assert_derived_view_membership_constraints (const gchar *path)
{
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);

    assert_bootstrap_query_succeeds (connection,
        "INSERT INTO derived_view_memberships ("
        "membership_id, account_id, view_id, message_id, uid, is_visible, "
        "rule_version_hash, materialized_at_unix_us"
        ") VALUES ("
        "'derived-membership-1', 'account-1', 'view-1', 'message-1', 1, TRUE, "
        "'rule-hash-1', 1000" ");");
    assert_bootstrap_query_succeeds (connection,
        "INSERT INTO derived_view_memberships ("
        "membership_id, account_id, view_id, message_id, uid, is_visible, "
        "rule_version_hash, materialized_at_unix_us"
        ") VALUES ("
        "'derived-membership-2', 'account-1', 'view-1', 'message-2', 2, TRUE, "
        "'rule-hash-1', 1001" ");");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO derived_view_memberships ("
        "membership_id, account_id, view_id, message_id, uid, is_visible, "
        "rule_version_hash, materialized_at_unix_us"
        ") VALUES ("
        "'derived-membership-1', 'account-1', 'view-2', 'message-3', 1, TRUE, "
        "'rule-hash-1', 1002" ");");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO derived_view_memberships ("
        "membership_id, account_id, view_id, message_id, uid, is_visible, "
        "rule_version_hash, materialized_at_unix_us"
        ") VALUES ("
        "'derived-membership-duplicate-uid', 'account-1', 'view-1', "
        "'message-3', 1, TRUE, 'rule-hash-1', 1003" ");");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO derived_view_memberships ("
        "membership_id, account_id, view_id, message_id, uid, is_visible, "
        "rule_version_hash, materialized_at_unix_us"
        ") VALUES ("
        "'derived-membership-duplicate-message-rule', 'account-1', 'view-1', "
        "'message-1', 3, TRUE, 'rule-hash-1', 1004" ");");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO derived_view_memberships ("
        "membership_id, account_id, view_id, message_id, uid, is_visible, "
        "rule_version_hash, materialized_at_unix_us"
        ") VALUES ("
        "'derived-membership-uid-zero', 'account-1', 'view-1', 'message-4', "
        "0, TRUE, 'rule-hash-1', 1005" ");");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO derived_view_memberships ("
        "membership_id, account_id, view_id, message_id, uid, is_visible, "
        "rule_version_hash, materialized_at_unix_us"
        ") VALUES ("
        "'derived-membership-null-account', NULL, 'view-1', 'message-5', "
        "4, TRUE, 'rule-hash-1', 1006" ");");

    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);
}

static void
seed_object_reachability_fixture (duckdb_connection connection)
{
    assert_bootstrap_query_succeeds (connection,
        "INSERT INTO objects (object_id, size_bytes) VALUES "
        "('sha256:derived', 103),"
        "('sha256:hidden', 102),"
        "('sha256:orphan', 105),"
        "('sha256:shared', 104)," "('sha256:visible', 101);");
    assert_bootstrap_query_succeeds (connection,
        "INSERT INTO messages (message_id, account_id, object_id, "
        "journal_offset, journal_sequence) VALUES "
        "('message-derived', 'account-1', 'sha256:derived', 11, 1),"
        "('message-hidden', 'account-1', 'sha256:hidden', 12, 2),"
        "('message-shared-hidden', 'account-1', 'sha256:shared', 13, 3),"
        "('message-shared-visible', 'account-1', 'sha256:shared', 14, 4),"
        "('message-visible', 'account-1', 'sha256:visible', 15, 5),"
        "('message-orphan', 'account-1', 'sha256:orphan', 16, 6);");
    assert_bootstrap_query_succeeds (connection,
        "INSERT INTO mailbox_memberships ("
        "membership_id, account_id, mailbox_id, message_id, uid, "
        "internal_date_unix_us, journal_offset, journal_sequence, is_visible"
        ") VALUES "
        "('membership-hidden', 'account-1', 'mailbox-inbox', "
        "'message-hidden', 1, 1000, 12, 2, FALSE),"
        "('membership-shared-hidden', 'account-1', 'mailbox-inbox', "
        "'message-shared-hidden', 2, 1001, 13, 3, FALSE),"
        "('membership-shared-visible', 'account-1', 'mailbox-inbox', "
        "'message-shared-visible', 3, 1002, 14, 4, TRUE),"
        "('membership-visible', 'account-1', 'mailbox-inbox', "
        "'message-visible', 4, 1003, 15, 5, TRUE);");
    assert_bootstrap_query_succeeds (connection,
        "INSERT INTO derived_view_memberships ("
        "membership_id, account_id, view_id, message_id, uid, is_visible, "
        "rule_version_hash, materialized_at_unix_us"
        ") VALUES "
        "('derived-membership-derived', 'account-1', 'view-projects', "
        "'message-derived', 1, TRUE, 'rule-hash-1', 2000);");
}

static void
assert_message_attribute_tables_exist (const gchar *path)
{
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    g_assert_true (duckdb_table_exists (connection, "message_flags"));
    g_assert_true (duckdb_table_exists (connection, "message_keywords"));

    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);
}

static void
assert_message_header_table_v3_exists (const gchar *path)
{
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;
    static const TestDuckdbBootstrapColumn message_headers_columns[] = {
        {"message_id", "VARCHAR", TRUE},
        {"rfc_message_id", "VARCHAR", FALSE},
        {"duplicate_message_id_count", "UBIGINT", TRUE},
        {"subject", "VARCHAR", FALSE},
        {"from_addr", "VARCHAR", FALSE},
        {"to_addr", "VARCHAR", FALSE},
        {"cc_addr", "VARCHAR", FALSE},
        {"bcc_addr", "VARCHAR", FALSE},
        {"date_raw", "VARCHAR", FALSE},
        {"journal_offset", "UBIGINT", TRUE},
        {"journal_sequence", "UBIGINT", TRUE},
    };

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    g_assert_true (duckdb_table_exists (connection, "message_headers"));
    assert_bootstrap_table_schema (connection, "message_headers",
        message_headers_columns, G_N_ELEMENTS (message_headers_columns));
    assert_bootstrap_query_succeeds (connection,
        "INSERT INTO message_headers ("
        "message_id, duplicate_message_id_count, journal_offset, journal_sequence"
        ") VALUES ('message-1', 0, 10, 1);");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO message_headers ("
        "message_id, duplicate_message_id_count, journal_offset, journal_sequence"
        ") VALUES ('message-1', 0, 10, 1);");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO message_headers ("
        "message_id, duplicate_message_id_count, journal_offset, journal_sequence"
        ") VALUES ('message-2', NULL, 11, 2);");

    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);
}

static void
assert_message_header_table_missing (const gchar *path)
{
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    g_assert_false (duckdb_table_exists (connection, "message_headers"));

    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);
}

static void
assert_message_attribute_tables_missing (const gchar *path)
{
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    g_assert_false (duckdb_table_exists (connection, "message_flags"));
    g_assert_false (duckdb_table_exists (connection, "message_keywords"));

    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);
}

static void
set_materialization_checkpoint_fields (WyreboxSchemaMigrationMetadataState
    *state)
{
    g_assert_nonnull (state);

    state->materialization_checkpoint_present = TRUE;
    state->materialization_checkpoint_journal_offset = 8192;
    state->materialization_checkpoint_sequence = 1234;
}

static void
set_materialization_manifest_fields (WyreboxMaterializationManifest *manifest)
{
    g_assert_nonnull (manifest);

    manifest->run_id = g_strdup ("run-20260619-0001");
    manifest->start_journal_offset = 100;
    manifest->start_journal_sequence = 1;
    manifest->end_journal_offset = 400;
    manifest->end_journal_sequence = 7;
    manifest->materialized_schema_version =
        wyrebox_schema_migration_get_current_schema_version ();
    manifest->object_store_identity = g_strdup ("s3://wyrebox-tests/main");
    manifest->rule_package_version = g_strdup ("ruleset-7");
    manifest->view_package_version = g_strdup ("views-3");
    manifest->engine_version = g_strdup ("duckdb-1.4.0");
    manifest->created_at_unix_us = 1718760000000000ULL;
    manifest->completion_status = g_strdup ("completed");
}

static void
set_materialization_manifest_fields_for_run (WyreboxMaterializationManifest
    *manifest, const gchar *run_id, guint64 created_at_unix_us)
{
    set_materialization_manifest_fields (manifest);
    g_free (manifest->run_id);
    manifest->run_id = g_strdup (run_id);
    manifest->created_at_unix_us = created_at_unix_us;
}

static void
set_failed_materialization_manifest_fields (WyreboxMaterializationManifest
    *manifest)
{
    g_assert_nonnull (manifest);

    set_materialization_manifest_fields (manifest);
    g_free (manifest->completion_status);
    manifest->completion_status = g_strdup ("failed");
    manifest->error_state = g_strdup ("compaction interrupted");
}

static void
set_materialization_artifact_checksum_fields
    (WyreboxMaterializationArtifactChecksum *checksum)
{
    g_assert_nonnull (checksum);

    checksum->run_id = g_strdup ("run-20260619-0001");
    checksum->artifact_kind = g_strdup ("table");
    checksum->artifact_name = g_strdup ("messages");
    checksum->row_count = 42;
    checksum->checksum_algorithm = g_strdup ("xxh3-64");
    checksum->logical_checksum = g_strdup ("9b4b8c9d7b6f5a10");
}

static void
assert_materialization_artifact_checksums_schema (duckdb_connection connection)
{
    static const TestDuckdbBootstrapColumn checksum_columns[] = {
        {"run_id", "VARCHAR", TRUE},
        {"artifact_kind", "VARCHAR", TRUE},
        {"artifact_name", "VARCHAR", TRUE},
        {"row_count", "UBIGINT", TRUE},
        {"checksum_algorithm", "VARCHAR", TRUE},
        {"logical_checksum", "VARCHAR", TRUE},
    };

    assert_bootstrap_table_schema (connection,
        "materialization_artifact_checksums", checksum_columns,
        G_N_ELEMENTS (checksum_columns));
}

static void
assert_materialization_manifest_row (duckdb_connection connection,
    const WyreboxMaterializationManifest *manifest)
{
    g_autofree gchar *manifest_run_id = NULL;
    g_autofree gchar *object_store_identity = NULL;
    g_autofree gchar *rule_package_version = NULL;
    g_autofree gchar *view_package_version = NULL;
    g_autofree gchar *engine_version = NULL;
    g_autofree gchar *completion_status = NULL;
    g_autofree gchar *error_state = NULL;

    g_assert_nonnull (manifest);

    manifest_run_id = query_string (connection,
            "SELECT run_id FROM materialization_manifests WHERE run_id = "
            "'" "run-20260619-0001" "';");
    object_store_identity = query_string (connection,
            "SELECT object_store_identity FROM materialization_manifests WHERE run_id = "
            "'" "run-20260619-0001" "';");
    rule_package_version = query_string (connection,
            "SELECT rule_package_version FROM materialization_manifests WHERE run_id = "
            "'" "run-20260619-0001" "';");
    view_package_version = query_string (connection,
            "SELECT view_package_version FROM materialization_manifests WHERE run_id = "
            "'" "run-20260619-0001" "';");
    engine_version = query_string (connection,
            "SELECT engine_version FROM materialization_manifests WHERE run_id = "
            "'" "run-20260619-0001" "';");
    completion_status = query_string (connection,
            "SELECT completion_status FROM materialization_manifests WHERE run_id = "
            "'" "run-20260619-0001" "';");
    error_state = query_string (connection,
            "SELECT COALESCE(error_state, '') FROM materialization_manifests WHERE run_id = "
            "'" "run-20260619-0001" "';");

    g_assert_cmpstr (manifest_run_id, ==, manifest->run_id);
    g_assert_cmpint (query_int64 (connection,
        "SELECT start_journal_offset FROM materialization_manifests WHERE run_id = 'run-20260619-0001';"),
        ==, (gint64)manifest->start_journal_offset);
    g_assert_cmpint (query_int64 (connection,
        "SELECT start_journal_sequence FROM materialization_manifests WHERE run_id = 'run-20260619-0001';"),
        ==, (gint64)manifest->start_journal_sequence);
    g_assert_cmpint (query_int64 (connection,
        "SELECT end_journal_offset FROM materialization_manifests WHERE run_id = 'run-20260619-0001';"),
        ==, (gint64)manifest->end_journal_offset);
    g_assert_cmpint (query_int64 (connection,
        "SELECT end_journal_sequence FROM materialization_manifests WHERE run_id = 'run-20260619-0001';"),
        ==, (gint64)manifest->end_journal_sequence);
    g_assert_cmpint (query_int64 (connection,
        "SELECT materialized_schema_version FROM materialization_manifests WHERE run_id = 'run-20260619-0001';"),
        ==, (gint64)manifest->materialized_schema_version);
    g_assert_cmpstr (object_store_identity, ==,
        manifest->object_store_identity);
    g_assert_cmpstr (rule_package_version, ==, manifest->rule_package_version);
    g_assert_cmpstr (view_package_version, ==, manifest->view_package_version);
    g_assert_cmpstr (engine_version, ==, manifest->engine_version);
    g_assert_cmpint (query_int64 (connection,
        "SELECT created_at_unix_us FROM materialization_manifests WHERE run_id = 'run-20260619-0001';"),
        ==, (gint64)manifest->created_at_unix_us);
    g_assert_cmpstr (completion_status, ==, manifest->completion_status);
    g_assert_cmpstr (error_state, ==, manifest->error_state != NULL ?
        manifest->error_state : "");
}

static void
test_missing_metadata_load (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_auto (WyreboxSchemaMigrationMetadataState) loaded = { 0 };
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    g_assert_true (wyrebox_schema_metadata_store_load (store, &loaded, &error));
    g_assert_no_error (error);
    g_assert_false (loaded.schema_version_present);
    g_assert_false (loaded.materialization_checkpoint_present);
    g_assert_cmpuint (loaded.materialization_checkpoint_journal_offset, ==, 0);
    g_assert_cmpuint (loaded.materialization_checkpoint_sequence, ==, 0);
    g_assert_false (loaded.checkpoint_precondition_satisfied);
}

static void
test_save_and_load_schema_version_roundtrip (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_auto (WyreboxSchemaMigrationMetadataState) loaded = { 0 };
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxSchemaMigrationMetadataState) original = { 0 };

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    original.schema_version_present = TRUE;
    original.schema_version =
        wyrebox_schema_migration_get_first_supported_schema_version ();

    g_assert_true (wyrebox_schema_metadata_store_save (store, &original,
        &error));
    g_assert_no_error (error);

    g_clear_error (&error);
    g_assert_true (wyrebox_schema_metadata_store_load (store, &loaded, &error));
    g_assert_no_error (error);
    g_assert_true (loaded.schema_version_present);
    g_assert_cmpuint (loaded.schema_version, ==, original.schema_version);
    g_assert_false (loaded.checkpoint_precondition_satisfied);
}

static void
test_save_and_load_materialization_checkpoint_roundtrip (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxSchemaMigrationMetadataState) loaded = { 0 };
    g_auto (WyreboxSchemaMigrationMetadataState) original = { 0 };

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    original.schema_version_present = TRUE;
    original.schema_version =
        wyrebox_schema_migration_get_first_supported_schema_version ();
    set_materialization_checkpoint_fields (&original);

    g_assert_true (wyrebox_schema_metadata_store_save (store, &original,
        &error));
    g_assert_no_error (error);

    g_clear_error (&error);
    g_assert_true (wyrebox_schema_metadata_store_load (store, &loaded, &error));
    g_assert_no_error (error);
    g_assert_true (loaded.materialization_checkpoint_present);
    g_assert_cmpuint (loaded.materialization_checkpoint_journal_offset, ==,
        original.materialization_checkpoint_journal_offset);
    g_assert_cmpuint (loaded.materialization_checkpoint_sequence, ==,
        original.materialization_checkpoint_sequence);
    g_assert_cmpuint (loaded.schema_version, ==, original.schema_version);
}

static void
test_save_and_load_materialization_manifest_roundtrip (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxMaterializationManifest) loaded = { 0 };
    g_auto (WyreboxMaterializationManifest) original = { 0 };

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    set_materialization_manifest_fields (&original);

    g_assert_true (wyrebox_schema_metadata_store_save_materialization_manifest
            (store, &original, &error));
    g_assert_no_error (error);

    g_clear_error (&error);
    g_assert_true (wyrebox_schema_metadata_store_load_materialization_manifest
            (store, original.run_id, &loaded, &error));
    g_assert_no_error (error);

    g_assert_cmpstr (loaded.run_id, ==, original.run_id);
    g_assert_cmpuint (loaded.start_journal_offset, ==,
        original.start_journal_offset);
    g_assert_cmpuint (loaded.start_journal_sequence, ==,
        original.start_journal_sequence);
    g_assert_cmpuint (loaded.end_journal_offset, ==,
        original.end_journal_offset);
    g_assert_cmpuint (loaded.end_journal_sequence, ==,
        original.end_journal_sequence);
    g_assert_cmpuint (loaded.materialized_schema_version, ==,
        original.materialized_schema_version);
    g_assert_cmpstr (loaded.object_store_identity, ==,
        original.object_store_identity);
    g_assert_cmpstr (loaded.rule_package_version, ==,
        original.rule_package_version);
    g_assert_cmpstr (loaded.view_package_version, ==,
        original.view_package_version);
    g_assert_cmpstr (loaded.engine_version, ==, original.engine_version);
    g_assert_cmpuint (loaded.created_at_unix_us, ==,
        original.created_at_unix_us);
    g_assert_cmpstr (loaded.completion_status, ==, original.completion_status);
    g_assert_null (loaded.error_state);
    g_assert_true (wyrebox_materialization_manifest_equal (&original, &loaded));
}

static void
test_duckdb_store_materialization_manifest_roundtrip (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxMaterializationManifest) original = { 0 };
    g_auto (WyreboxMaterializationManifest) loaded = { 0 };
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);

    set_materialization_manifest_fields (&original);

    g_assert_true (wyrebox_schema_metadata_store_save_materialization_manifest
            (store, &original, &error));
    g_assert_no_error (error);

    g_clear_error (&error);
    g_assert_true (wyrebox_schema_metadata_store_load_materialization_manifest
            (store, original.run_id, &loaded, &error));
    g_assert_no_error (error);
    g_assert_cmpstr (loaded.run_id, ==, original.run_id);

    g_clear_object (&store);

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    assert_materialization_manifest_row (connection, &original);

    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);
    remove_directory_tree (root);
}

static void
test_load_latest_materialization_manifest_roundtrip (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxMaterializationManifest) older = { 0 };
    g_auto (WyreboxMaterializationManifest) newer = { 0 };
    g_auto (WyreboxMaterializationManifest) loaded = { 0 };

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    set_materialization_manifest_fields_for_run (&older,
        "run-20260619-0001", 1718760000000000ULL);
    set_materialization_manifest_fields_for_run (&newer,
        "run-20260619-0002", 1718760001000000ULL);

    g_assert_true (wyrebox_schema_metadata_store_save_materialization_manifest
            (store, &older, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_save_materialization_manifest
            (store, &newer, &error));
    g_assert_no_error (error);

    g_clear_error (&error);
    g_assert_true
        (wyrebox_schema_metadata_store_load_latest_materialization_manifest
            (store, &loaded, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_materialization_manifest_equal (&newer, &loaded));
}

static void
test_duckdb_store_load_latest_materialization_manifest_roundtrip (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxMaterializationManifest) older = { 0 };
    g_auto (WyreboxMaterializationManifest) newer = { 0 };
    g_auto (WyreboxMaterializationManifest) loaded = { 0 };

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);

    set_materialization_manifest_fields_for_run (&older,
        "run-20260619-0001", 1718760000000000ULL);
    set_materialization_manifest_fields_for_run (&newer,
        "run-20260619-0002", 1718760001000000ULL);

    g_assert_true (wyrebox_schema_metadata_store_save_materialization_manifest
            (store, &older, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_save_materialization_manifest
            (store, &newer, &error));
    g_assert_no_error (error);

    g_clear_error (&error);
    g_assert_true
        (wyrebox_schema_metadata_store_load_latest_materialization_manifest
            (store, &loaded, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_materialization_manifest_equal (&newer, &loaded));

    remove_directory_tree (root);
}

static void
test_save_and_load_materialization_artifact_checksum_roundtrip (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxMaterializationManifest) manifest = { 0 };
    g_auto (WyreboxMaterializationArtifactChecksum) original = { 0 };
    g_auto (WyreboxMaterializationArtifactChecksum) loaded = { 0 };

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    set_materialization_manifest_fields (&manifest);
    g_assert_true (wyrebox_schema_metadata_store_save_materialization_manifest
            (store, &manifest, &error));
    g_assert_no_error (error);

    set_materialization_artifact_checksum_fields (&original);
    g_assert_true
        (wyrebox_schema_metadata_store_save_materialization_artifact_checksum
            (store, &original, &error));
    g_assert_no_error (error);

    g_clear_error (&error);
    g_assert_true
        (wyrebox_schema_metadata_store_load_materialization_artifact_checksum
            (store, original.run_id, original.artifact_kind,
        original.artifact_name,
        &loaded, &error));
    g_assert_no_error (error);

    g_assert_cmpstr (loaded.run_id, ==, original.run_id);
    g_assert_cmpstr (loaded.artifact_kind, ==, original.artifact_kind);
    g_assert_cmpstr (loaded.artifact_name, ==, original.artifact_name);
    g_assert_cmpuint (loaded.row_count, ==, original.row_count);
    g_assert_cmpstr (loaded.checksum_algorithm, ==,
        original.checksum_algorithm);
    g_assert_cmpstr (loaded.logical_checksum, ==, original.logical_checksum);
}

static void
test_duckdb_store_materialization_artifact_checksum_roundtrip (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxMaterializationManifest) manifest = { 0 };
    g_auto (WyreboxMaterializationArtifactChecksum) original = { 0 };
    g_auto (WyreboxMaterializationArtifactChecksum) loaded = { 0 };
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);

    set_materialization_manifest_fields (&manifest);
    g_assert_true (wyrebox_schema_metadata_store_save_materialization_manifest
            (store, &manifest, &error));
    g_assert_no_error (error);

    set_materialization_artifact_checksum_fields (&original);
    g_assert_true
        (wyrebox_schema_metadata_store_save_materialization_artifact_checksum
            (store, &original, &error));
    g_assert_no_error (error);

    g_clear_error (&error);
    g_assert_true
        (wyrebox_schema_metadata_store_load_materialization_artifact_checksum
            (store, original.run_id, original.artifact_kind,
        original.artifact_name,
        &loaded, &error));
    g_assert_no_error (error);
    g_assert_cmpstr (loaded.logical_checksum, ==, original.logical_checksum);

    g_clear_object (&store);

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    assert_materialization_artifact_checksums_schema (connection);

    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);
    remove_directory_tree (root);
}

static void
test_materialization_manifest_validation_rejects_missing_inputs (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxMaterializationManifest) manifest = { 0 };

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    set_materialization_manifest_fields (&manifest);
    g_clear_pointer (&manifest.run_id, g_free);

    g_assert_false (wyrebox_schema_metadata_store_save_materialization_manifest
            (store, &manifest, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
}

static void
test_materialization_manifest_validation_rejects_failed_status_without_error
    (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxMaterializationManifest) manifest = { 0 };

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    set_failed_materialization_manifest_fields (&manifest);
    g_clear_pointer (&manifest.error_state, g_free);

    g_assert_false (wyrebox_schema_metadata_store_save_materialization_manifest
            (store, &manifest, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
}

static void
test_materialization_artifact_checksum_rejects_duplicate_key (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxMaterializationManifest) manifest = { 0 };
    g_auto (WyreboxMaterializationArtifactChecksum) checksum = { 0 };

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    set_materialization_manifest_fields (&manifest);
    g_assert_true (wyrebox_schema_metadata_store_save_materialization_manifest
            (store, &manifest, &error));
    g_assert_no_error (error);

    set_materialization_artifact_checksum_fields (&checksum);
    g_assert_true
        (wyrebox_schema_metadata_store_save_materialization_artifact_checksum
            (store, &checksum, &error));
    g_assert_no_error (error);

    g_clear_error (&error);
    g_assert_false
        (wyrebox_schema_metadata_store_save_materialization_artifact_checksum
            (store, &checksum, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_EXISTS);
}

static void
test_materialization_artifact_checksum_rejects_missing_manifest (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxMaterializationArtifactChecksum) checksum = { 0 };

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    set_materialization_artifact_checksum_fields (&checksum);
    g_assert_false
        (wyrebox_schema_metadata_store_save_materialization_artifact_checksum
            (store, &checksum, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
}

static void
test_materialization_artifact_checksum_rejects_failed_manifest (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxMaterializationManifest) manifest = { 0 };
    g_auto (WyreboxMaterializationArtifactChecksum) checksum = { 0 };

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    set_failed_materialization_manifest_fields (&manifest);
    g_assert_true (wyrebox_schema_metadata_store_save_materialization_manifest
            (store, &manifest, &error));
    g_assert_no_error (error);

    set_materialization_artifact_checksum_fields (&checksum);
    g_clear_pointer (&checksum.run_id, g_free);
    checksum.run_id = g_strdup (manifest.run_id);
    g_assert_false
        (wyrebox_schema_metadata_store_save_materialization_artifact_checksum
            (store, &checksum, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_FAILED);
}

static void
test_materialization_artifact_checksum_validation_rejects_missing_inputs (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxMaterializationManifest) manifest = { 0 };
    g_auto (WyreboxMaterializationArtifactChecksum) checksum = { 0 };

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    set_materialization_manifest_fields (&manifest);
    g_assert_true (wyrebox_schema_metadata_store_save_materialization_manifest
            (store, &manifest, &error));
    g_assert_no_error (error);

    set_materialization_artifact_checksum_fields (&checksum);
    g_clear_pointer (&checksum.logical_checksum, g_free);
    g_assert_false
        (wyrebox_schema_metadata_store_save_materialization_artifact_checksum
            (store, &checksum, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
}

static void
test_materialization_manifest_equal_detects_drift (void)
{
    g_auto (WyreboxMaterializationManifest) left = { 0 };
    g_auto (WyreboxMaterializationManifest) right = { 0 };

    set_materialization_manifest_fields (&left);
    set_materialization_manifest_fields (&right);

    g_assert_true (wyrebox_materialization_manifest_equal (&left, &right));

    g_free (right.engine_version);
    right.engine_version = g_strdup ("duckdb-1.4.1");
    g_assert_false (wyrebox_materialization_manifest_equal (&left, &right));
}

static void
test_transient_checkpoint_precondition_is_not_persisted (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxSchemaMigrationMetadataState) loaded = { 0 };
    g_auto (WyreboxSchemaMigrationMetadataState) original = { 0 };

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    original.schema_version_present = TRUE;
    original.schema_version =
        wyrebox_schema_migration_get_first_supported_schema_version ();
    original.checkpoint_precondition_satisfied = TRUE;

    g_assert_true (wyrebox_schema_metadata_store_save (store, &original,
        &error));
    g_assert_no_error (error);

    g_clear_error (&error);
    g_assert_true (wyrebox_schema_metadata_store_load (store, &loaded, &error));
    g_assert_no_error (error);
    g_assert_false (loaded.checkpoint_precondition_satisfied);
}

static void
test_save_failure_preserves_prior_state (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxSchemaMigrationMetadataState) loaded = { 0 };
    g_auto (WyreboxSchemaMigrationMetadataState) base_state = { 0 };
    g_auto (WyreboxSchemaMigrationMetadataState) failed_state = { 0 };

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    base_state.schema_version_present = TRUE;
    base_state.schema_version =
        wyrebox_schema_migration_get_first_supported_schema_version ();
    set_materialization_checkpoint_fields (&base_state);

    g_assert_true (wyrebox_schema_metadata_store_save (store, &base_state,
        &error));
    g_assert_no_error (error);

    failed_state.schema_version_present = TRUE;
    failed_state.schema_version =
        wyrebox_schema_migration_get_current_schema_version ();
    set_materialization_checkpoint_fields (&failed_state);
    failed_state.materialization_checkpoint_sequence = 5000;
    failed_state.materialization_checkpoint_journal_offset = 10000;

    wyrebox_schema_metadata_store_memory_set_next_save_failure (store, TRUE);
    g_assert_false (wyrebox_schema_metadata_store_save (store, &failed_state,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_FAILED);
    g_clear_error (&error);

    g_assert_true (wyrebox_schema_metadata_store_load (store, &loaded, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (loaded.materialization_checkpoint_journal_offset, ==,
        base_state.materialization_checkpoint_journal_offset);
    g_assert_cmpuint (loaded.materialization_checkpoint_sequence, ==,
        base_state.materialization_checkpoint_sequence);
    g_assert_cmpuint (loaded.schema_version, ==, base_state.schema_version);
}

static void
test_memory_store_accepts_legacy_bootstrap_migration_operation (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_LEGACY_BOOTSTRAP,
            0,
            wyrebox_schema_migration_get_first_supported_schema_version (),
            &error));
    g_assert_no_error (error);
}

static void
test_memory_store_accepts_add_message_attribute_tables_migration_operation
    (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_ATTRIBUTE_TABLES,
            wyrebox_schema_migration_get_first_supported_schema_version (),
            2, &error));
    g_assert_no_error (error);
}

static void
test_memory_store_accepts_add_message_header_table_migration_operation (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_HEADER_TABLE,
            2, 3, &error));
    g_assert_no_error (error);
}

static void
test_memory_store_accepts_add_derived_view_memberships_migration_operation
    (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_DERIVED_VIEW_MEMBERSHIPS,
            3, 4, &error));
    g_assert_no_error (error);
}

static void
test_memory_store_accepts_scope_derived_views_by_account_migration_operation
    (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_SCOPE_DERIVED_VIEWS_BY_ACCOUNT,
            4, 5, &error));
    g_assert_no_error (error);
}

static void
test_memory_store_accepts_add_message_header_sender_domain_migration_operation
    (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_HEADER_SENDER_DOMAIN,
            5, 6, &error));
    g_assert_no_error (error);
}

static void
test_memory_store_accepts_add_message_header_date_unix_us_migration_operation
    (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_HEADER_DATE_UNIX_US,
            6, wyrebox_schema_migration_get_current_schema_version (), &error));
    g_assert_no_error (error);
}

static void
test_memory_store_accepts_add_object_reachability_view_migration_operation
    (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    guint64 source_version = 0;
    guint64 target_version = 0;

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    target_version = wyrebox_schema_migration_get_current_schema_version ();
    source_version = target_version - 1;

    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_OBJECT_REACHABILITY_VIEW,
            source_version, target_version, &error));
    g_assert_no_error (error);
}

static void
test_memory_store_accepts_add_message_fact_extractions_migration_operation
    (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    guint64 target_version = 0;

    store = wyrebox_schema_metadata_store_new_memory ();
    target_version = wyrebox_schema_migration_get_current_schema_version ();

    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_FACT_EXTRACTIONS,
            target_version - 1, target_version, &error));
    g_assert_no_error (error);
}

static void
test_memory_store_accepts_add_derived_view_refresh_state_migration_operation
    (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    guint64 target_version = 0;

    store = wyrebox_schema_metadata_store_new_memory ();
    target_version = wyrebox_schema_migration_get_current_schema_version ();

    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_DERIVED_VIEW_REFRESH_STATE,
            target_version - 1, target_version, &error));
    g_assert_no_error (error);
}

static void
test_memory_store_accepts_add_mailbox_membership_journal_item_and_tombstones_migration_operation
    (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    guint64 target_version = 0;

    store = wyrebox_schema_metadata_store_new_memory ();
    target_version = wyrebox_schema_migration_get_current_schema_version ();

    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MAILBOX_MEMBERSHIP_JOURNAL_ITEM_AND_TOMBSTONES,
            target_version - 1, target_version, &error));
    g_assert_no_error (error);
}

static void
test_memory_store_accepts_add_mailbox_identities_migration_operation (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    guint64 target_version = 0;

    store = wyrebox_schema_metadata_store_new_memory ();
    target_version = wyrebox_schema_migration_get_current_schema_version ();

    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MAILBOX_IDENTITIES,
            target_version - 1, target_version, &error));
    g_assert_no_error (error);
}

static void
test_memory_store_rejects_unknown_migration_operation (void)
{
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_memory ();
    g_assert_nonnull (store);

    g_assert_false (wyrebox_schema_metadata_store_apply_migration_operation
            (store, (WyreboxSchemaMetadataStoreMigrationOperation)999, 0,
        wyrebox_schema_migration_get_first_supported_schema_version (),
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
}

static char *
make_duckdb_path (char **out_root)
{
    g_autofree char *root = NULL;

    g_assert_nonnull (out_root);

    root = g_dir_make_tmp ("wyrebox-schema-metadata-store-XXXXXX", NULL);
    g_assert_nonnull (root);

    *out_root = g_steal_pointer (&root);
    return g_build_filename (*out_root, "schema.duckdb", NULL);
}

static void
test_duckdb_store_missing_metadata_load (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_auto (WyreboxSchemaMigrationMetadataState) loaded = { 0 };
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);

    g_assert_true (wyrebox_schema_metadata_store_load (store, &loaded, &error));
    g_assert_no_error (error);
    g_assert_false (loaded.schema_version_present);
    g_assert_false (loaded.materialization_checkpoint_present);
    g_assert_false (loaded.checkpoint_precondition_satisfied);

    g_clear_object (&store);
    remove_directory_tree (root);
}

static void
test_duckdb_store_accepts_legacy_bootstrap_migration_operation (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);

    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_LEGACY_BOOTSTRAP,
            0,
            wyrebox_schema_migration_get_first_supported_schema_version (),
            &error));
    g_assert_no_error (error);

    g_clear_object (&store);
    remove_directory_tree (root);
}

static void
test_duckdb_store_add_message_attribute_tables_migration_operation (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);

    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_ATTRIBUTE_TABLES,
            wyrebox_schema_migration_get_first_supported_schema_version (), 2,
            &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_ATTRIBUTE_TABLES,
            wyrebox_schema_migration_get_first_supported_schema_version (), 2,
            &error));
    g_assert_no_error (error);

    assert_message_attribute_tables_exist (path);
    assert_message_header_table_missing (path);

    g_clear_object (&store);
    remove_directory_tree (root);
}

static void
test_duckdb_store_add_message_header_table_migration_operation (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);

    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_HEADER_TABLE,
            2, 3, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_HEADER_TABLE,
            2, 3, &error));
    g_assert_no_error (error);

    assert_message_header_table_v3_exists (path);

    g_clear_object (&store);
    remove_directory_tree (root);
}

static void
test_duckdb_store_add_message_header_date_unix_us_migration_operation (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;
    static const TestDuckdbBootstrapColumn message_headers_columns[] = {
        {"message_id", "VARCHAR", TRUE},
        {"rfc_message_id", "VARCHAR", FALSE},
        {"duplicate_message_id_count", "UBIGINT", TRUE},
        {"subject", "VARCHAR", FALSE},
        {"from_addr", "VARCHAR", FALSE},
        {"sender_domain", "VARCHAR", FALSE},
        {"to_addr", "VARCHAR", FALSE},
        {"cc_addr", "VARCHAR", FALSE},
        {"bcc_addr", "VARCHAR", FALSE},
        {"date_raw", "VARCHAR", FALSE},
        {"date_unix_us", "BIGINT", FALSE},
        {"journal_offset", "UBIGINT", TRUE},
        {"journal_sequence", "UBIGINT", TRUE},
    };

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);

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
    g_clear_object (&store);

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    assert_bootstrap_query_succeeds (connection,
        "INSERT INTO message_headers ("
        "message_id, duplicate_message_id_count, date_raw, journal_offset, "
        "journal_sequence"
        ") VALUES "
        "('valid', 0, 'Fri, 12 Jun 2026 05:00:00 -0500', 10, 1),"
        "('malformed', 0, 'Fri, 12 Jun 2026 10:00:00 EST', 11, 2),"
        "('obsolete-year', 0, 'Fri, 12 Jun 126 05:00:00 -0500', 12, 3),"
        "('old-current-year', 0, 'Fri, 12 Jun 1899 05:00:00 -0500', 13, 4),"
        "('missing', 0, NULL, 14, 5);");
    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_HEADER_DATE_UNIX_US,
            6, wyrebox_schema_migration_get_current_schema_version (), &error));
    g_assert_no_error (error);

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    assert_bootstrap_table_schema (connection, "message_headers",
        message_headers_columns, G_N_ELEMENTS (message_headers_columns));
    g_assert_cmpint (query_int64 (connection,
        "SELECT date_unix_us FROM message_headers WHERE "
        "message_id = 'valid';"), ==, 1781258400000000);
    g_assert_true (query_is_null (connection,
        "SELECT date_unix_us FROM message_headers WHERE "
        "message_id = 'malformed';"));
    g_assert_cmpint (query_int64 (connection,
        "SELECT date_unix_us FROM message_headers WHERE "
        "message_id = 'obsolete-year';"), ==, 1781258400000000);
    g_assert_true (query_is_null (connection,
        "SELECT date_unix_us FROM message_headers WHERE "
        "message_id = 'old-current-year';"));
    g_assert_true (query_is_null (connection,
        "SELECT date_unix_us FROM message_headers WHERE "
        "message_id = 'missing';"));

    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);
    g_clear_object (&store);
    remove_directory_tree (root);
}

static void
test_duckdb_store_add_message_header_provenance_spans_migration_operation (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;
    static const TestDuckdbBootstrapColumn message_headers_columns[] = {
        {"message_id", "VARCHAR", TRUE},
        {"rfc_message_id", "VARCHAR", FALSE},
        {"duplicate_message_id_count", "UBIGINT", TRUE},
        {"subject", "VARCHAR", FALSE},
        {"from_addr", "VARCHAR", FALSE},
        {"sender_domain", "VARCHAR", FALSE},
        {"to_addr", "VARCHAR", FALSE},
        {"cc_addr", "VARCHAR", FALSE},
        {"bcc_addr", "VARCHAR", FALSE},
        {"date_raw", "VARCHAR", FALSE},
        {"date_unix_us", "BIGINT", FALSE},
        {"journal_offset", "UBIGINT", TRUE},
        {"journal_sequence", "UBIGINT", TRUE},
        {"message_id_span_start", "UBIGINT", FALSE},
        {"message_id_span_end", "UBIGINT", FALSE},
        {"subject_span_start", "UBIGINT", FALSE},
        {"subject_span_end", "UBIGINT", FALSE},
    };

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);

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
    g_clear_object (&store);

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    assert_bootstrap_query_succeeds (connection,
        "INSERT INTO message_headers ("
        "message_id, duplicate_message_id_count, date_raw, journal_offset, "
        "journal_sequence"
        ") VALUES "
        "('valid', 0, 'Fri, 12 Jun 2026 05:00:00 -0500', 10, 1),"
        "('malformed', 0, 'Fri, 12 Jun 2026 10:00:00 EST', 11, 2),"
        "('obsolete-year', 0, 'Fri, 12 Jun 126 05:00:00 -0500', 12, 3),"
        "('old-current-year', 0, 'Fri, 12 Jun 1899 05:00:00 -0500', 13, 4),"
        "('missing', 0, NULL, 14, 5);");
    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_HEADER_DATE_UNIX_US,
            6, 7, &error));
    g_assert_no_error (error);
    g_clear_object (&store);

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_HEADER_PROVENANCE_SPANS,
            8, wyrebox_schema_migration_get_current_schema_version (), &error));
    g_assert_no_error (error);

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    assert_bootstrap_table_schema (connection, "message_headers",
        message_headers_columns, G_N_ELEMENTS (message_headers_columns));
    g_assert_true (query_is_null (connection,
        "SELECT message_id_span_start FROM message_headers WHERE "
        "message_id = 'valid';"));
    g_assert_true (query_is_null (connection,
        "SELECT subject_span_end FROM message_headers WHERE "
        "message_id = 'missing';"));
    g_assert_cmpint (query_int64 (connection,
        "SELECT date_unix_us FROM message_headers WHERE "
        "message_id = 'valid';"), ==, 1781258400000000);

    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);
    g_clear_object (&store);
    remove_directory_tree (root);
}

static void
test_duckdb_store_add_object_reachability_view_migration_operation (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_LEGACY_BOOTSTRAP,
            0,
            wyrebox_schema_migration_get_first_supported_schema_version (),
            &error));
    g_assert_no_error (error);

    g_clear_object (&store);

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    seed_object_reachability_fixture (connection);
    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_OBJECT_REACHABILITY_VIEW,
            wyrebox_schema_migration_get_current_schema_version () - 1,
            wyrebox_schema_migration_get_current_schema_version (), &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_OBJECT_REACHABILITY_VIEW,
            wyrebox_schema_migration_get_current_schema_version () - 1,
            wyrebox_schema_migration_get_current_schema_version (), &error));
    g_assert_no_error (error);

    g_clear_object (&store);
    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);

    g_assert_true (duckdb_view_exists (connection, "object_reachability"));
    assert_object_reachability_view_schema (connection);
    assert_object_reachability_row (connection, "sha256:visible", 1, 1, 0,
        TRUE, FALSE);
    assert_object_reachability_row (connection, "sha256:hidden", 1, 0, 0,
        FALSE, TRUE);
    assert_object_reachability_row (connection, "sha256:derived", 1, 0, 1,
        FALSE, TRUE);
    assert_object_reachability_row (connection, "sha256:shared", 2, 1, 0,
        TRUE, FALSE);
    assert_object_reachability_row (connection, "sha256:orphan", 1, 0, 0,
        FALSE, TRUE);

    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);
    remove_directory_tree (root);
}

static void
test_duckdb_store_add_message_fact_extractions_migration_operation (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;
    guint64 target_version =
        wyrebox_schema_migration_get_current_schema_version ();

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_LEGACY_BOOTSTRAP,
            0,
            wyrebox_schema_migration_get_first_supported_schema_version (),
            &error));
    g_assert_no_error (error);
    for (guint i = 0; i < 2; i++) {
        g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation
                (store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MESSAGE_FACT_EXTRACTIONS,
            target_version - 1, target_version, &error));
        g_assert_no_error (error);
    }
    g_clear_object (&store);

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    g_assert_true (duckdb_table_exists (connection,
        "message_fact_extractions"));
    assert_bootstrap_query_succeeds (connection,
        "INSERT INTO message_fact_extractions (account_id, message_id, "
        "fact_count, journal_offset, journal_sequence) "
        "VALUES ('account-1', 'journal:0:1', 2, 0, 1);");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO message_fact_extractions (account_id, message_id, "
        "fact_count, journal_offset, journal_sequence) "
        "VALUES ('account-1', 'journal:0:1', 0, 0, 2);");
    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);
    remove_directory_tree (root);
}

static void
test_duckdb_store_add_derived_view_refresh_state_migration_operation (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;
    guint64 target_version =
        wyrebox_schema_migration_get_current_schema_version ();

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_LEGACY_BOOTSTRAP,
            0,
            wyrebox_schema_migration_get_first_supported_schema_version (),
            &error));
    g_assert_no_error (error);
    for (guint i = 0; i < 2; i++) {
        g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation
                (store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_DERIVED_VIEW_REFRESH_STATE,
            target_version - 1, target_version, &error));
        g_assert_no_error (error);
    }
    g_clear_object (&store);

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    g_assert_true (duckdb_table_exists (connection,
        "derived_view_refresh_state"));
    assert_bootstrap_query_succeeds (connection,
        "INSERT INTO derived_view_refresh_state (account_id, "
        "refresh_config_hash, refreshed_journal_sequence) "
        "VALUES ('account-1', 'sha256:abc', 7);");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO derived_view_refresh_state (account_id, "
        "refresh_config_hash, refreshed_journal_sequence) "
        "VALUES ('account-1', 'sha256:def', 8);");
    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);
    remove_directory_tree (root);
}

static void
test_duckdb_store_add_mailbox_membership_journal_item_and_tombstones_migration_operation
    (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;
    guint64 target_version =
        wyrebox_schema_migration_get_current_schema_version ();
    static const TestDuckdbBootstrapColumn mailbox_memberships_columns[] = {
        {"membership_id", "VARCHAR", TRUE},
        {"account_id", "VARCHAR", TRUE},
        {"mailbox_id", "VARCHAR", TRUE},
        {"message_id", "VARCHAR", TRUE},
        {"uid", "UBIGINT", TRUE},
        {"internal_date_unix_us", "UBIGINT", TRUE},
        {"journal_offset", "UBIGINT", TRUE},
        {"journal_sequence", "UBIGINT", TRUE},
        {"journal_item", "UBIGINT", TRUE},
        {"is_visible", "BOOLEAN", TRUE},
        {"expunged_journal_offset", "UBIGINT", FALSE},
        {"expunged_journal_sequence", "UBIGINT", FALSE},
    };

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_LEGACY_BOOTSTRAP,
            0,
            wyrebox_schema_migration_get_first_supported_schema_version (),
            &error));
    g_assert_no_error (error);
    g_clear_object (&store);

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    assert_bootstrap_query_succeeds (connection,
        "DROP VIEW IF EXISTS object_reachability;");
    assert_bootstrap_query_succeeds (connection,
        "DROP TABLE mailbox_memberships;");
    assert_bootstrap_query_succeeds (connection,
        "CREATE TABLE mailbox_memberships ("
        "membership_id VARCHAR PRIMARY KEY,"
        "account_id VARCHAR NOT NULL,"
        "mailbox_id VARCHAR NOT NULL,"
        "message_id VARCHAR NOT NULL,"
        "uid UBIGINT NOT NULL CHECK(uid >= 1),"
        "internal_date_unix_us UBIGINT NOT NULL,"
        "journal_offset UBIGINT NOT NULL,"
        "journal_sequence UBIGINT NOT NULL,"
        "is_visible BOOLEAN NOT NULL,"
        "UNIQUE(mailbox_id, uid),"
        "UNIQUE(journal_offset, journal_sequence, mailbox_id)" ");");
    seed_object_reachability_fixture (connection);
    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    for (guint i = 0; i < 2; i++) {
        g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation
                (store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MAILBOX_MEMBERSHIP_JOURNAL_ITEM_AND_TOMBSTONES,
            target_version - 1, target_version, &error));
        g_assert_no_error (error);
    }
    g_clear_object (&store);

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    assert_bootstrap_table_schema (connection, "mailbox_memberships",
        mailbox_memberships_columns,
        G_N_ELEMENTS (mailbox_memberships_columns));
    g_assert_cmpint (query_int64 (connection,
        "SELECT journal_item FROM mailbox_memberships "
        "WHERE membership_id = 'membership-visible';"), ==, 0);
    g_assert_true (query_is_null (connection,
        "SELECT expunged_journal_offset FROM mailbox_memberships "
        "WHERE membership_id = 'membership-visible';"));
    assert_bootstrap_query_succeeds (connection,
        "UPDATE mailbox_memberships SET is_visible = FALSE, "
        "expunged_journal_offset = 99, expunged_journal_sequence = 9 "
        "WHERE membership_id = 'membership-visible';");
    g_assert_true (duckdb_view_exists (connection, "object_reachability"));
    assert_object_reachability_row (connection, "sha256:visible", 1, 0, 0,
        FALSE, TRUE);
    assert_bootstrap_query_succeeds (connection,
        "INSERT INTO mailbox_memberships ("
        "membership_id, account_id, mailbox_id, message_id, uid, "
        "internal_date_unix_us, journal_offset, journal_sequence, "
        "journal_item, is_visible"
        ") VALUES ("
        "'membership-item-1', 'account-1', 'mailbox-inbox', "
        "'message-orphan', 5, 1004, 15, 5, 1, TRUE" ");");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO mailbox_memberships ("
        "membership_id, account_id, mailbox_id, message_id, uid, "
        "internal_date_unix_us, journal_offset, journal_sequence, "
        "journal_item, is_visible"
        ") VALUES ("
        "'membership-item-dup', 'account-1', 'mailbox-inbox', "
        "'message-orphan', 6, 1005, 15, 5, 1, TRUE" ");");
    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);
    remove_directory_tree (root);
}

static void
test_duckdb_store_add_mailbox_identities_migration_operation (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;
    guint64 target_version =
        wyrebox_schema_migration_get_current_schema_version ();
    static const TestDuckdbBootstrapColumn mailbox_identities_columns[] = {
        {"account_id", "VARCHAR", TRUE},
        {"namespace_kind", "VARCHAR", TRUE},
        {"namespace_id", "VARCHAR", TRUE},
        {"mailbox_guid", "VARCHAR", TRUE},
        {"journal_offset", "UBIGINT", TRUE},
        {"journal_sequence", "UBIGINT", TRUE},
    };

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_LEGACY_BOOTSTRAP,
            0,
            wyrebox_schema_migration_get_first_supported_schema_version (),
            &error));
    g_assert_no_error (error);
    for (guint i = 0; i < 2; i++) {
        g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation
                (store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_ADD_MAILBOX_IDENTITIES,
            target_version - 1, target_version, &error));
        g_assert_no_error (error);
    }
    g_clear_object (&store);

    g_assert_cmpint (duckdb_open (path, &database), ==, DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==, DuckDBSuccess);
    assert_bootstrap_table_schema (connection, "mailbox_identities",
        mailbox_identities_columns,
        G_N_ELEMENTS (mailbox_identities_columns));
    assert_bootstrap_query_succeeds (connection,
        "INSERT INTO mailbox_identities VALUES ("
        "'account-1', 'mailbox', 'inbox:account-1', "
        "'01890a5d-ac96-774b-bcce-b302099a8057', 0, 1);");
    assert_bootstrap_query_succeeds (connection,
        "INSERT INTO mailbox_identities VALUES ("
        "'account-1', 'derived_view', 'inbox:account-1', "
        "'01890a5d-ac96-774b-bcce-b302099a8058', 64, 2);");
    /* Same key. */
    assert_bootstrap_query_fails (connection,
        "INSERT INTO mailbox_identities VALUES ("
        "'account-1', 'mailbox', 'inbox:account-1', "
        "'01890a5d-ac96-774b-bcce-b302099a8059', 128, 3);");
    /* GUID already bound to another key. */
    assert_bootstrap_query_fails (connection,
        "INSERT INTO mailbox_identities VALUES ("
        "'account-2', 'mailbox', 'inbox:account-2', "
        "'01890a5d-ac96-774b-bcce-b302099a8057', 128, 3);");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO mailbox_identities VALUES ("
        "'account-2', 'folder', 'inbox:account-2', "
        "'01890a5d-ac96-774b-bcce-b302099a805a', 128, 3);");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO mailbox_identities VALUES ("
        "'account-2', 'mailbox', 'inbox:account-2', 'short', 128, 3);");
    assert_bootstrap_query_fails (connection,
        "INSERT INTO mailbox_identities VALUES ("
        "'account-2', 'mailbox', 'inbox:account-2', "
        "'01890a5d-ac96-774b-bcce-b302099a805b', 128, 0);");
    g_assert_cmpint (query_int64 (connection,
        "SELECT count(*) FROM mailbox_identities;"), ==, 2);
    (void)duckdb_disconnect (&connection);
    (void)duckdb_close (&database);
    remove_directory_tree (root);
}

static void
test_duckdb_store_legacy_bootstrap_creates_catalog_tables (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);

    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_LEGACY_BOOTSTRAP,
            0,
            wyrebox_schema_migration_get_first_supported_schema_version (),
            &error));
    g_assert_no_error (error);

    assert_bootstrap_catalog_schema (path);
    assert_mailbox_membership_constraints (path);
    assert_derived_view_membership_constraints (path);
    assert_message_attribute_tables_missing (path);
    assert_message_header_table_missing (path);

    g_clear_object (&store);
    remove_directory_tree (root);
}

static void
test_duckdb_store_legacy_bootstrap_creates_catalog_tables_twice (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);

    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_LEGACY_BOOTSTRAP,
            0,
            wyrebox_schema_migration_get_first_supported_schema_version (),
            &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation (
            store,
            WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_LEGACY_BOOTSTRAP,
            0,
            wyrebox_schema_migration_get_first_supported_schema_version (),
            &error));
    g_assert_no_error (error);
    assert_message_attribute_tables_missing (path);
    assert_message_header_table_missing (path);

    assert_bootstrap_catalog_schema (path);

    g_clear_object (&store);
    remove_directory_tree (root);
}

static void
test_duckdb_store_schema_version_roundtrip (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_auto (WyreboxSchemaMigrationMetadataState) original = { 0 };
    g_auto (WyreboxSchemaMigrationMetadataState) loaded = { 0 };
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);

    original.schema_version_present = TRUE;
    original.schema_version =
        wyrebox_schema_migration_get_current_schema_version ();
    g_assert_true (wyrebox_schema_metadata_store_save (store, &original,
        &error));
    g_assert_no_error (error);
    g_clear_object (&store);

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);
    g_assert_true (wyrebox_schema_metadata_store_load (store, &loaded, &error));
    g_assert_no_error (error);

    g_assert_true (loaded.schema_version_present);
    g_assert_cmpuint (loaded.schema_version, ==, original.schema_version);
    g_assert_false (loaded.checkpoint_precondition_satisfied);

    g_clear_object (&store);
    remove_directory_tree (root);
}

static void
test_duckdb_store_materialization_checkpoint_roundtrip (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_auto (WyreboxSchemaMigrationMetadataState) original = { 0 };
    g_auto (WyreboxSchemaMigrationMetadataState) loaded = { 0 };
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);

    original.schema_version_present = TRUE;
    original.schema_version =
        wyrebox_schema_migration_get_current_schema_version ();
    set_materialization_checkpoint_fields (&original);
    g_assert_true (wyrebox_schema_metadata_store_save (store, &original,
        &error));
    g_assert_no_error (error);
    g_clear_object (&store);

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);
    g_assert_true (wyrebox_schema_metadata_store_load (store, &loaded, &error));
    g_assert_no_error (error);

    g_assert_true (loaded.schema_version_present);
    g_assert_true (loaded.materialization_checkpoint_present);
    g_assert_cmpuint (loaded.materialization_checkpoint_journal_offset, ==,
        original.materialization_checkpoint_journal_offset);
    g_assert_cmpuint (loaded.materialization_checkpoint_sequence, ==,
        original.materialization_checkpoint_sequence);
    g_assert_false (loaded.checkpoint_precondition_satisfied);

    g_clear_object (&store);
    remove_directory_tree (root);
}

static void
test_duckdb_store_transient_precondition_not_persisted (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_auto (WyreboxSchemaMigrationMetadataState) original = { 0 };
    g_auto (WyreboxSchemaMigrationMetadataState) loaded = { 0 };
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);

    original.schema_version_present = TRUE;
    original.schema_version =
        wyrebox_schema_migration_get_current_schema_version ();
    original.checkpoint_precondition_satisfied = TRUE;
    g_assert_true (wyrebox_schema_metadata_store_save (store, &original,
        &error));
    g_assert_no_error (error);
    g_clear_object (&store);

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);
    g_assert_true (wyrebox_schema_metadata_store_load (store, &loaded, &error));
    g_assert_no_error (error);

    g_assert_true (loaded.schema_version_present);
    g_assert_cmpuint (loaded.schema_version, ==, original.schema_version);
    g_assert_false (loaded.checkpoint_precondition_satisfied);

    g_clear_object (&store);
    remove_directory_tree (root);
}

static void
test_duckdb_store_cleared_state_removes_persisted_rows (void)
{
    g_autofree char *root = NULL;
    g_autofree char *path = make_duckdb_path (&root);
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_auto (WyreboxSchemaMigrationMetadataState) original = { 0 };
    g_auto (WyreboxSchemaMigrationMetadataState) cleared = { 0 };
    g_auto (WyreboxSchemaMigrationMetadataState) loaded = { 0 };
    g_autoptr (GError) error = NULL;

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);

    original.schema_version_present = TRUE;
    original.schema_version =
        wyrebox_schema_migration_get_current_schema_version ();
    set_materialization_checkpoint_fields (&original);
    g_assert_true (wyrebox_schema_metadata_store_save (store, &original,
        &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_save (store, &cleared,
        &error));
    g_assert_no_error (error);
    g_clear_object (&store);

    store = wyrebox_schema_metadata_store_new_duckdb (path, &error);
    g_assert_no_error (error);
    g_assert_nonnull (store);
    g_assert_true (wyrebox_schema_metadata_store_load (store, &loaded, &error));
    g_assert_no_error (error);

    g_assert_false (loaded.schema_version_present);
    g_assert_false (loaded.materialization_checkpoint_present);
    g_assert_false (loaded.checkpoint_precondition_satisfied);

    g_clear_object (&store);
    remove_directory_tree (root);
}

int
main (int argc, char **argv)
{
    g_test_init (&argc, &argv, NULL);

    g_test_add_func ("/migration/schema-metadata-store/missing-metadata-load",
        test_missing_metadata_load);
    g_test_add_func (
        "/migration/schema-metadata-store/schema-version-roundtrip",
        test_save_and_load_schema_version_roundtrip);
    g_test_add_func
        ("/migration/schema-metadata-store/materialization-checkpoint-roundtrip",
        test_save_and_load_materialization_checkpoint_roundtrip);
    g_test_add_func
        ("/migration/schema-metadata-store/materialization-manifest-roundtrip",
        test_save_and_load_materialization_manifest_roundtrip);
    g_test_add_func
    (
        "/migration/schema-metadata-store/materialization-manifest-latest-roundtrip",
        test_load_latest_materialization_manifest_roundtrip);
    g_test_add_func
    (
        "/migration/schema-metadata-store/duckdb-materialization-manifest-roundtrip",
        test_duckdb_store_materialization_manifest_roundtrip);
    g_test_add_func
    (
        "/migration/schema-metadata-store/duckdb-materialization-manifest-latest-roundtrip",
        test_duckdb_store_load_latest_materialization_manifest_roundtrip);
    g_test_add_func
    (
        "/migration/schema-metadata-store/materialization-manifest-validation-missing-inputs",
        test_materialization_manifest_validation_rejects_missing_inputs);
    g_test_add_func
    (
        "/migration/schema-metadata-store/materialization-manifest-validation-failed-status-without-error",
        test_materialization_manifest_validation_rejects_failed_status_without_error);
    g_test_add_func
    (
        "/migration/schema-metadata-store/materialization-manifest-equal-detects-drift",
        test_materialization_manifest_equal_detects_drift);
    g_test_add_func
    (
        "/migration/schema-metadata-store/materialization-artifact-checksum-roundtrip",
        test_save_and_load_materialization_artifact_checksum_roundtrip);
    g_test_add_func
    (
        "/migration/schema-metadata-store/duckdb-materialization-artifact-checksum-roundtrip",
        test_duckdb_store_materialization_artifact_checksum_roundtrip);
    g_test_add_func
    (
        "/migration/schema-metadata-store/materialization-artifact-checksum-duplicate-key",
        test_materialization_artifact_checksum_rejects_duplicate_key);
    g_test_add_func
    (
        "/migration/schema-metadata-store/materialization-artifact-checksum-missing-manifest",
        test_materialization_artifact_checksum_rejects_missing_manifest);
    g_test_add_func
    (
        "/migration/schema-metadata-store/materialization-artifact-checksum-failed-manifest",
        test_materialization_artifact_checksum_rejects_failed_manifest);
    g_test_add_func
    (
        "/migration/schema-metadata-store/materialization-artifact-checksum-validation-missing-inputs",
        test_materialization_artifact_checksum_validation_rejects_missing_inputs);
    g_test_add_func
        ("/migration/schema-metadata-store/transient-precondition-not-persisted",
        test_transient_checkpoint_precondition_is_not_persisted);
    g_test_add_func
        ("/migration/schema-metadata-store/save-failure-preserves-state",
        test_save_failure_preserves_prior_state);
    g_test_add_func ("/migration/schema-metadata-store/"
        "memory-store-accepts-legacy-bootstrap-operation",
        test_memory_store_accepts_legacy_bootstrap_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/"
        "memory-store-accepts-add-message-attribute-tables-operation",
        test_memory_store_accepts_add_message_attribute_tables_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/"
        "memory-store-accepts-add-message-header-table-operation",
        test_memory_store_accepts_add_message_header_table_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/"
        "memory-store-accepts-add-derived-view-memberships-operation",
        test_memory_store_accepts_add_derived_view_memberships_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/"
        "memory-store-accepts-scope-derived-views-by-account-operation",
        test_memory_store_accepts_scope_derived_views_by_account_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/"
        "memory-store-accepts-add-message-header-sender-domain-operation",
        test_memory_store_accepts_add_message_header_sender_domain_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/"
        "memory-store-accepts-add-message-header-date-unix-us-operation",
        test_memory_store_accepts_add_message_header_date_unix_us_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/"
        "memory-store-accepts-add-object-reachability-view-operation",
        test_memory_store_accepts_add_object_reachability_view_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/"
        "memory-store-accepts-add-message-fact-extractions-operation",
        test_memory_store_accepts_add_message_fact_extractions_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/"
        "memory-store-accepts-add-derived-view-refresh-state-operation",
        test_memory_store_accepts_add_derived_view_refresh_state_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/"
        "memory-store-accepts-add-mailbox-membership-journal-item-and-tombstones-operation",
        test_memory_store_accepts_add_mailbox_membership_journal_item_and_tombstones_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/"
        "memory-store-accepts-add-mailbox-identities-operation",
        test_memory_store_accepts_add_mailbox_identities_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/"
        "memory-store-rejects-unknown-operation",
        test_memory_store_rejects_unknown_migration_operation);
    g_test_add_func
        ("/migration/schema-metadata-store/duckdb-store/missing-metadata-load",
        test_duckdb_store_missing_metadata_load);
    g_test_add_func ("/migration/schema-metadata-store/duckdb-store/"
        "accepts-legacy-bootstrap-operation",
        test_duckdb_store_accepts_legacy_bootstrap_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/duckdb-store/"
        "add-message-attribute-tables-operation",
        test_duckdb_store_add_message_attribute_tables_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/duckdb-store/"
        "add-message-header-table-operation",
        test_duckdb_store_add_message_header_table_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/duckdb-store/"
        "add-message-header-date-unix-us-operation",
        test_duckdb_store_add_message_header_date_unix_us_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/duckdb-store/"
        "add-message-header-provenance-spans-operation",
        test_duckdb_store_add_message_header_provenance_spans_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/duckdb-store/"
        "add-object-reachability-view-operation",
        test_duckdb_store_add_object_reachability_view_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/duckdb-store/"
        "add-message-fact-extractions-operation",
        test_duckdb_store_add_message_fact_extractions_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/duckdb-store/"
        "add-derived-view-refresh-state-operation",
        test_duckdb_store_add_derived_view_refresh_state_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/duckdb-store/"
        "add-mailbox-membership-journal-item-and-tombstones-operation",
        test_duckdb_store_add_mailbox_membership_journal_item_and_tombstones_migration_operation);
    g_test_add_func ("/migration/schema-metadata-store/duckdb-store/"
        "add-mailbox-identities-operation",
        test_duckdb_store_add_mailbox_identities_migration_operation);
    g_test_add_func
        ("/migration/schema-metadata-store/duckdb-store/"
        "legacy-bootstrap-creates-catalog-tables",
        test_duckdb_store_legacy_bootstrap_creates_catalog_tables);
    g_test_add_func
        ("/migration/schema-metadata-store/duckdb-store/"
        "legacy-bootstrap-creates-catalog-tables-twice",
        test_duckdb_store_legacy_bootstrap_creates_catalog_tables_twice);
    g_test_add_func
    (
        "/migration/schema-metadata-store/duckdb-store/schema-version-roundtrip",
        test_duckdb_store_schema_version_roundtrip);
    g_test_add_func ("/migration/schema-metadata-store/duckdb-store/"
        "materialization-checkpoint-roundtrip",
        test_duckdb_store_materialization_checkpoint_roundtrip);
    g_test_add_func ("/migration/schema-metadata-store/duckdb-store/"
        "transient-precondition-not-persisted",
        test_duckdb_store_transient_precondition_not_persisted);
    g_test_add_func ("/migration/schema-metadata-store/duckdb-store/"
        "cleared-state-removes-persisted-rows",
        test_duckdb_store_cleared_state_removes_persisted_rows);

    return g_test_run ();
}
