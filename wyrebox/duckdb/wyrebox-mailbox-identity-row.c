#include "wyrebox-mailbox-identity-row.h"

static void
identity_row_result_clear (duckdb_result *result)
{
    duckdb_destroy_result (result);
}

static void
identity_row_statement_clear (duckdb_prepared_statement *statement)
{
    duckdb_destroy_prepare (statement);
}

/* *INDENT-OFF* */
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (duckdb_result, identity_row_result_clear)
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (duckdb_prepared_statement,
    identity_row_statement_clear)
/* *INDENT-ON* */

static gboolean
identity_row_prepare (duckdb_connection connection, const gchar *sql,
    duckdb_prepared_statement *out_statement, GError **error)
{
    if (duckdb_prepare (connection, sql, out_statement) == DuckDBSuccess)
        return TRUE;

    g_set_error (error,
        G_IO_ERROR,
        G_IO_ERROR_FAILED,
        "DuckDB mailbox identity prepare failed: %s",
        *out_statement != NULL &&
        duckdb_prepare_error (*out_statement) != NULL ?
        duckdb_prepare_error (*out_statement) : sql);
    return FALSE;
}

static gboolean
identity_row_bind_key (duckdb_prepared_statement statement,
    const WyreboxMailboxIdentityAssignedPayload *payload,
    const gchar *namespace_kind, GError **error)
{
    if (duckdb_bind_varchar (statement, 1, payload->account_id) ==
        DuckDBSuccess &&
        duckdb_bind_varchar (statement, 2, namespace_kind) == DuckDBSuccess &&
        duckdb_bind_varchar (statement, 3, payload->namespace_id) ==
        DuckDBSuccess)
        return TRUE;

    g_set_error (error,
        G_IO_ERROR,
        G_IO_ERROR_FAILED,
        "DuckDB mailbox identity key bind failed");
    return FALSE;
}

static gboolean
identity_row_count (duckdb_prepared_statement statement, guint64 *out_count,
    GError **error)
{
    g_auto (duckdb_result) result = { 0 };

    if (duckdb_execute_prepared (statement, &result) != DuckDBSuccess) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "DuckDB mailbox identity count failed: %s",
            duckdb_result_error (&result) != NULL ?
            duckdb_result_error (&result) : "unknown DuckDB error");
        return FALSE;
    }

    if (duckdb_row_count (&result) != 1 || duckdb_column_count (&result) != 1 ||
        duckdb_value_is_null (&result, 0, 0)) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "DuckDB mailbox identity count returned malformed data");
        return FALSE;
    }

    *out_count = (guint64)duckdb_value_uint64 (&result, 0, 0);
    return TRUE;
}

gboolean
wyrebox_mailbox_identity_row_insert (duckdb_connection connection,
    const WyreboxMailboxIdentityAssignedPayload *payload,
    guint64 journal_offset, guint64 journal_sequence, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    g_auto (duckdb_result) result = { 0 };
    const gchar *namespace_kind = NULL;
    guint64 existing = 0;
    guint64 bound = 0;

    g_return_val_if_fail (connection != NULL, FALSE);
    g_return_val_if_fail (payload != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    namespace_kind = wyrebox_mailbox_identity_namespace_kind_to_string
            (payload->namespace_kind);
    if (namespace_kind == NULL) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "mailbox identity at sequence %" G_GUINT64_FORMAT
            " has an unknown namespace kind %d", journal_sequence,
            (int)payload->namespace_kind);
        return FALSE;
    }

    if (!identity_row_prepare (connection,
        "SELECT count(*) FROM mailbox_identities "
        "WHERE account_id = ? AND namespace_kind = ? AND namespace_id = ?;",
        &statement, error) ||
        !identity_row_bind_key (statement, payload, namespace_kind, error) ||
        !identity_row_count (statement, &existing, error))
        return FALSE;

    if (existing != 0)
        return TRUE;

    duckdb_destroy_prepare (&statement);
    if (!identity_row_prepare (connection,
        "SELECT count(*) FROM mailbox_identities WHERE mailbox_guid = ?;",
        &statement, error))
        return FALSE;
    if (duckdb_bind_varchar (statement, 1, payload->mailbox_guid) !=
        DuckDBSuccess) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "DuckDB mailbox identity GUID bind failed");
        return FALSE;
    }
    if (!identity_row_count (statement, &bound, error))
        return FALSE;

    if (bound != 0) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "mailbox GUID %s at sequence %" G_GUINT64_FORMAT
            " is already bound to another mailbox", payload->mailbox_guid,
            journal_sequence);
        return FALSE;
    }

    duckdb_destroy_prepare (&statement);
    if (!identity_row_prepare (connection,
        "INSERT INTO mailbox_identities ("
        "account_id, namespace_kind, namespace_id, mailbox_guid, "
        "journal_offset, journal_sequence) VALUES (?, ?, ?, ?, ?, ?);",
        &statement, error) ||
        !identity_row_bind_key (statement, payload, namespace_kind, error))
        return FALSE;
    if (duckdb_bind_varchar (statement, 4, payload->mailbox_guid) !=
        DuckDBSuccess ||
        duckdb_bind_uint64 (statement, 5, journal_offset) != DuckDBSuccess ||
        duckdb_bind_uint64 (statement, 6, journal_sequence) != DuckDBSuccess) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "DuckDB mailbox identity value bind failed");
        return FALSE;
    }

    if (duckdb_execute_prepared (statement, &result) == DuckDBSuccess)
        return TRUE;

    /* Identity rows are account-owned: a constraint violation is data. */
    g_set_error (error,
        G_IO_ERROR,
        duckdb_result_error_type (&result) == DUCKDB_ERROR_CONSTRAINT ?
        G_IO_ERROR_INVALID_DATA : G_IO_ERROR_FAILED,
        "DuckDB mailbox identity insert failed: %s",
        duckdb_result_error (&result) != NULL ?
        duckdb_result_error (&result) : "unknown DuckDB error");
    return FALSE;
}
