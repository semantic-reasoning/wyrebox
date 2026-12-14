#include "wyrebox-delivery-materializer.h"
#include "wyrebox-daemon-user-keyword.h"
#include "wyrebox-duckdb-shared.h"
#include "wyrebox-mailbox-identity-row.h"
#include "wyrebox-rfc5322-date.h"

#include <duckdb.h>
#include <gio/gio.h>
#include <string.h>

struct _WyreboxDeliveryMaterializer
{
    GObject parent_instance;

    gchar *path;
    duckdb_database database;
    duckdb_connection connection;
};

G_DEFINE_TYPE (WyreboxDeliveryMaterializer, wyrebox_delivery_materializer,
    G_TYPE_OBJECT);

#define MATERIALIZER_MAILBOX_UIDVALIDITY 1

static void
duckdb_result_clear (duckdb_result *result)
{
    duckdb_destroy_result (result);
}

/* *INDENT-OFF* */
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (duckdb_result, duckdb_result_clear)
/* *INDENT-ON* */

static void
duckdb_prepared_statement_clear (duckdb_prepared_statement *statement)
{
    duckdb_destroy_prepare (statement);
}

/* *INDENT-OFF* */
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (duckdb_prepared_statement,
    duckdb_prepared_statement_clear)
/* *INDENT-ON* */

static gboolean
materializer_query (WyreboxDeliveryMaterializer *self, const gchar *sql,
    GError **error)
{
    g_auto (duckdb_result) result = { 0 };

    if (duckdb_query (self->connection, sql, &result) != DuckDBSuccess) {
        const char *detail = duckdb_result_error (&result);

        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "DuckDB delivery materializer query failed: %s",
            detail != NULL ? detail : sql);
        return FALSE;
    }

    return TRUE;
}

static gboolean
materializer_prepare (WyreboxDeliveryMaterializer *self, const gchar *sql,
    duckdb_prepared_statement *out_statement, GError **error)
{
    if (duckdb_prepare (self->connection, sql,
        out_statement) != DuckDBSuccess) {
        const char *detail = *out_statement != NULL ?
            duckdb_prepare_error (*out_statement) : NULL;

        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "DuckDB delivery materializer prepare failed: %s",
            detail != NULL ? detail : sql);
        return FALSE;
    }

    return TRUE;
}

static gboolean
materializer_execute_prepared_full (duckdb_prepared_statement statement,
    gboolean constraint_is_invalid_data, GError **error)
{
    g_auto (duckdb_result) result = { 0 };

    if (duckdb_execute_prepared (statement, &result) != DuckDBSuccess) {
        const char *detail = duckdb_result_error (&result);
        gboolean invalid_data = constraint_is_invalid_data &&
            duckdb_result_error_type (&result) == DUCKDB_ERROR_CONSTRAINT;

        g_set_error (error,
            G_IO_ERROR,
            invalid_data ? G_IO_ERROR_INVALID_DATA : G_IO_ERROR_FAILED,
            "DuckDB delivery materializer statement failed: %s",
            detail != NULL ? detail : "unknown DuckDB error");
        return FALSE;
    }

    return TRUE;
}

/*
 * For statements that write account-owned rows: a constraint violation is
 * deterministic for the account and is reported as G_IO_ERROR_INVALID_DATA.
 * Writes to rows that are not owned by an account, such as the checkpoint,
 * must use materializer_execute_prepared_full() with FALSE.
 */
static gboolean
materializer_execute_prepared (duckdb_prepared_statement statement,
    GError **error)
{
    return materializer_execute_prepared_full (statement, TRUE, error);
}

static gboolean
materializer_count_prepared (duckdb_prepared_statement statement,
    guint64 *out_count, GError **error)
{
    g_auto (duckdb_result) result = { 0 };

    if (duckdb_execute_prepared (statement, &result) != DuckDBSuccess) {
        const char *detail = duckdb_result_error (&result);

        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "DuckDB delivery materializer count failed: %s",
            detail != NULL ? detail : "unknown DuckDB error");
        return FALSE;
    }

    if (duckdb_row_count (&result) != 1 || duckdb_column_count (&result) != 1 ||
        duckdb_value_is_null (&result, 0, 0)) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "DuckDB delivery materializer count returned malformed data");
        return FALSE;
    }

    *out_count = (guint64)duckdb_value_uint64 (&result, 0, 0);
    return TRUE;
}

static gboolean
bind_varchar (duckdb_prepared_statement statement, idx_t index,
    const gchar *value, GError **error)
{
    if (duckdb_bind_varchar (statement, index, value) == DuckDBSuccess)
        return TRUE;

    g_set_error (error,
        G_IO_ERROR,
        G_IO_ERROR_FAILED,
        "DuckDB delivery materializer string bind failed at index %"
        G_GUINT64_FORMAT, (guint64)index);
    return FALSE;
}

static gboolean
bind_nullable_varchar (duckdb_prepared_statement statement, idx_t index,
    const gchar *value, GError **error)
{
    if (value == NULL) {
        if (duckdb_bind_null (statement, index) == DuckDBSuccess)
            return TRUE;

        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "DuckDB delivery materializer NULL bind failed at index %"
            G_GUINT64_FORMAT, (guint64)index);
        return FALSE;
    }

    return bind_varchar (statement, index, value, error);
}

static gboolean
bind_uint64 (duckdb_prepared_statement statement, idx_t index,
    guint64 value, GError **error)
{
    if (duckdb_bind_uint64 (statement, index, (uint64_t)value) == DuckDBSuccess)
        return TRUE;

    g_set_error (error,
        G_IO_ERROR,
        G_IO_ERROR_FAILED,
        "DuckDB delivery materializer uint64 bind failed at index %"
        G_GUINT64_FORMAT, (guint64)index);
    return FALSE;
}

static gboolean
bind_boolean (duckdb_prepared_statement statement, idx_t index,
    gboolean value, GError **error)
{
    if (duckdb_bind_boolean (statement, index, value) == DuckDBSuccess)
        return TRUE;

    g_set_error (error,
        G_IO_ERROR,
        G_IO_ERROR_FAILED,
        "DuckDB delivery materializer boolean bind failed at index %"
        G_GUINT64_FORMAT, (guint64)index);
    return FALSE;
}

static gboolean
bind_nullable_uint64 (duckdb_prepared_statement statement, idx_t index,
    gboolean has_value, guint64 value, GError **error)
{
    if (!has_value) {
        if (duckdb_bind_null (statement, index) == DuckDBSuccess)
            return TRUE;

        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "DuckDB delivery materializer NULL bind failed at index %"
            G_GUINT64_FORMAT, (guint64)index);
        return FALSE;
    }

    return bind_uint64 (statement, index, value, error);
}

static gboolean
bind_nullable_int64 (duckdb_prepared_statement statement, idx_t index,
    gboolean has_value, gint64 value, GError **error)
{
    if (!has_value) {
        if (duckdb_bind_null (statement, index) == DuckDBSuccess)
            return TRUE;

        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "DuckDB delivery materializer NULL bind failed at index %"
            G_GUINT64_FORMAT, (guint64)index);
        return FALSE;
    }

    if (duckdb_bind_int64 (statement, index, (int64_t)value) == DuckDBSuccess)
        return TRUE;

    g_set_error (error,
        G_IO_ERROR,
        G_IO_ERROR_FAILED,
        "DuckDB delivery materializer int64 bind failed at index %"
        G_GUINT64_FORMAT, (guint64)index);
    return FALSE;
}

static char *
extract_sender_domain_from_from_addr (const char *value)
{
    const char *at = NULL;
    const char *domain_start = NULL;
    const char *domain_end = NULL;

    if (value == NULL)
        return NULL;

    at = strrchr (value, '@');
    if (at == NULL || at[1] == '\0')
        return NULL;

    domain_start = at + 1;
    domain_end = domain_start;
    while (*domain_end != '\0' &&
        *domain_end != '>' &&
        *domain_end != ',' && !g_ascii_isspace (*domain_end)) {
        domain_end++;
    }

    if (domain_end == domain_start)
        return NULL;

    return g_ascii_strdown (domain_start, domain_end - domain_start);
}

static gboolean
materializer_select_uidnext (WyreboxDeliveryMaterializer *self,
    const gchar *account_id, const gchar *mailbox_id, guint64 *out_uidnext,
    GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    g_auto (duckdb_result) result = { 0 };
    idx_t row_count = 0;
    guint64 uidnext = 0;
    guint64 uidvalidity = 0;
    guint64 max_uid = 0;

    if (!materializer_prepare (self,
        "SELECT uidnext, uidvalidity FROM mailbox_uid_state "
        "WHERE account_id = ? AND namespace_kind = 'mailbox' "
        "AND namespace_id = ?;", &statement, error) ||
        !bind_varchar (statement, 1, account_id, error) ||
        !bind_varchar (statement, 2, mailbox_id, error))
        return FALSE;

    if (duckdb_execute_prepared (statement, &result) != DuckDBSuccess) {
        const char *detail = duckdb_result_error (&result);

        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "DuckDB delivery materializer uidnext select failed: %s",
            detail != NULL ? detail : "unknown DuckDB error");
        return FALSE;
    }

    row_count = duckdb_row_count (&result);
    if (row_count != 1 || duckdb_column_count (&result) != 2 ||
        duckdb_value_is_null (&result, 0, 0) ||
        duckdb_value_is_null (&result, 1, 0)) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "mailbox UID state is missing or malformed for %s/%s",
            account_id, mailbox_id);
        return FALSE;
    }

    uidnext = (guint64)duckdb_value_uint64 (&result, 0, 0);
    uidvalidity = (guint64)duckdb_value_uint64 (&result, 1, 0);
    if (uidvalidity != MATERIALIZER_MAILBOX_UIDVALIDITY) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "mailbox UID state has unexpected UIDVALIDITY for %s/%s",
            account_id, mailbox_id);
        return FALSE;
    }

    duckdb_destroy_prepare (&statement);
    if (!materializer_prepare (self,
        "SELECT COALESCE(MAX(uid), 0) FROM mailbox_memberships "
        "WHERE account_id = ? AND mailbox_id = ?;", &statement, error) ||
        !bind_varchar (statement, 1, account_id, error) ||
        !bind_varchar (statement, 2, mailbox_id, error) ||
        !materializer_count_prepared (statement, &max_uid, error))
        return FALSE;

    if (max_uid == G_MAXUINT64 || uidnext < max_uid + 1) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "mailbox UID state is stale for %s/%s", account_id, mailbox_id);
        return FALSE;
    }

    *out_uidnext = uidnext;
    return TRUE;
}

static gboolean
materializer_ensure_mailbox_exact (WyreboxDeliveryMaterializer *self,
    const gchar *account_id, const gchar *mailbox_id, const gchar *imap_name,
    GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    guint64 count = 0;

    if (!materializer_prepare (self,
        "SELECT COUNT(*) FROM mailboxes WHERE account_id = ? "
        "AND imap_name = ? AND mailbox_id <> ?;", &statement, error) ||
        !bind_varchar (statement, 1, account_id, error) ||
        !bind_varchar (statement, 2, imap_name, error) ||
        !bind_varchar (statement, 3, mailbox_id, error) ||
        !materializer_count_prepared (statement, &count, error))
        return FALSE;

    if (count != 0) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "mailbox name %s/%s is already owned by another mailbox",
            account_id, imap_name);
        return FALSE;
    }

    duckdb_destroy_prepare (&statement);
    if (!materializer_prepare (self,
        "SELECT COUNT(*) FROM mailboxes WHERE mailbox_id = ? "
        "AND account_id = ? AND imap_name = ? "
        "AND is_selectable = TRUE AND is_visible = TRUE;",
        &statement, error) ||
        !bind_varchar (statement, 1, mailbox_id, error) ||
        !bind_varchar (statement, 2, account_id, error) ||
        !bind_varchar (statement, 3, imap_name, error) ||
        !materializer_count_prepared (statement, &count, error))
        return FALSE;

    if (count == 1)
        return TRUE;

    g_set_error (error,
        G_IO_ERROR,
        G_IO_ERROR_INVALID_DATA,
        "mailbox %s does not match requested materialized state", mailbox_id);
    return FALSE;
}

static gboolean
materializer_insert_account (WyreboxDeliveryMaterializer *self,
    const gchar *account_id, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;

    return materializer_prepare (self,
               "INSERT OR IGNORE INTO accounts (account_id) VALUES (?);",
               &statement, error)
           && bind_varchar (statement, 1, account_id, error)
           && materializer_execute_prepared (statement, error);
}

static gboolean
materializer_ensure_mailbox (WyreboxDeliveryMaterializer *self,
    const gchar *account_id, const gchar *mailbox_id, const gchar *imap_name,
    GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;

    return materializer_prepare (self,
               "INSERT OR IGNORE INTO mailboxes ("
               "mailbox_id, account_id, imap_name, is_selectable, is_visible"
               ") VALUES (?, ?, ?, TRUE, TRUE);", &statement, error)
           && bind_varchar (statement, 1, mailbox_id, error)
           && bind_varchar (statement, 2, account_id, error)
           && bind_varchar (statement, 3, imap_name, error)
           && materializer_execute_prepared (statement, error)
           && materializer_ensure_mailbox_exact (self, account_id, mailbox_id,
               imap_name, error);
}

static gboolean
materializer_insert_uid_state (WyreboxDeliveryMaterializer *self,
    const gchar *account_id, const gchar *mailbox_id, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;

    return materializer_prepare (self,
               "INSERT OR IGNORE INTO mailbox_uid_state ("
               "account_id, namespace_kind, namespace_id, uidnext, uidvalidity"
               ") VALUES (?, 'mailbox', ?, 1, ?);", &statement, error)
           && bind_varchar (statement, 1, account_id, error)
           && bind_varchar (statement, 2, mailbox_id, error)
           && bind_uint64 (statement, 3, MATERIALIZER_MAILBOX_UIDVALIDITY,
               error)
           && materializer_execute_prepared (statement, error);
}

static gboolean
materializer_ensure_object (WyreboxDeliveryMaterializer *self,
    const WyreboxDeliveryProjectionRecord *record, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    guint64 count = 0;

    if (!materializer_prepare (self,
        "INSERT OR IGNORE INTO objects (object_id, size_bytes) "
        "VALUES (?, ?);", &statement, error)
        || !bind_varchar (statement, 1, record->object_key, error)
        || !bind_uint64 (statement, 2, record->size_bytes, error)
        || !materializer_execute_prepared (statement, error))
        return FALSE;

    duckdb_destroy_prepare (&statement);
    if (!materializer_prepare (self,
        "SELECT COUNT(*) FROM objects WHERE object_id = ? "
        "AND size_bytes = ?;", &statement, error) ||
        !bind_varchar (statement, 1, record->object_key, error) ||
        !bind_uint64 (statement, 2, record->size_bytes, error) ||
        !materializer_count_prepared (statement, &count, error))
        return FALSE;

    if (count == 1)
        return TRUE;

    g_set_error (error,
        G_IO_ERROR,
        G_IO_ERROR_INVALID_DATA,
        "object %s does not match requested materialized state",
        record->object_key);
    return FALSE;
}

static gboolean
materializer_ensure_message (WyreboxDeliveryMaterializer *self,
    const gchar *account_id, const gchar *message_id,
    const WyreboxDeliveryProjectionRecord *record, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    guint64 count = 0;

    if (!materializer_prepare (self,
        "INSERT OR IGNORE INTO messages ("
        "message_id, account_id, object_id, journal_offset, journal_sequence"
        ") VALUES (?, ?, ?, ?, ?);", &statement, error)
        || !bind_varchar (statement, 1, message_id, error)
        || !bind_varchar (statement, 2, account_id, error)
        || !bind_varchar (statement, 3, record->object_key, error)
        || !bind_uint64 (statement, 4, record->journal_offset, error)
        || !bind_uint64 (statement, 5, record->journal_sequence, error)
        || !materializer_execute_prepared (statement, error))
        return FALSE;

    duckdb_destroy_prepare (&statement);
    if (!materializer_prepare (self,
        "SELECT COUNT(*) FROM messages WHERE message_id = ? "
        "AND account_id = ? AND object_id = ? AND journal_offset = ? "
        "AND journal_sequence = ?;", &statement, error) ||
        !bind_varchar (statement, 1, message_id, error) ||
        !bind_varchar (statement, 2, account_id, error) ||
        !bind_varchar (statement, 3, record->object_key, error) ||
        !bind_uint64 (statement, 4, record->journal_offset, error) ||
        !bind_uint64 (statement, 5, record->journal_sequence, error) ||
        !materializer_count_prepared (statement, &count, error))
        return FALSE;

    if (count == 1)
        return TRUE;

    g_set_error (error,
        G_IO_ERROR,
        G_IO_ERROR_INVALID_DATA,
        "message %s does not match requested materialized state", message_id);
    return FALSE;
}

static gboolean
materializer_ensure_message_headers (WyreboxDeliveryMaterializer *self,
    const gchar *message_id, const WyreboxDeliveryProjectionRecord *record,
    GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    g_autofree gchar *sender_domain = NULL;
    gboolean has_date_unix_us = FALSE;
    gint64 date_unix_us = 0;
    gboolean has_message_id_span = record->message_id_span_valid;
    gboolean has_subject_span = record->subject_span_valid;
    guint64 count = 0;

    sender_domain = extract_sender_domain_from_from_addr (record->from);
    has_date_unix_us = wyrebox_rfc5322_date_parse_unix_us (record->date_raw,
            &date_unix_us);

    if (!materializer_prepare (self,
        "INSERT OR IGNORE INTO message_headers ("
        "message_id, rfc_message_id, duplicate_message_id_count, "
        "subject, from_addr, sender_domain, to_addr, cc_addr, bcc_addr, "
        "date_raw, date_unix_us, message_id_span_start, "
        "message_id_span_end, subject_span_start, subject_span_end, "
        "journal_offset, journal_sequence"
        ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);",
        &statement, error) ||
        !bind_varchar (statement, 1, message_id, error) ||
        !bind_nullable_varchar (statement, 2, record->rfc_message_id, error) ||
        !bind_uint64 (statement, 3, record->duplicate_message_id_count,
        error) ||
        !bind_nullable_varchar (statement, 4, record->subject, error) ||
        !bind_nullable_varchar (statement, 5, record->from, error) ||
        !bind_nullable_varchar (statement, 6, sender_domain, error) ||
        !bind_nullable_varchar (statement, 7, record->to, error) ||
        !bind_nullable_varchar (statement, 8, record->cc, error) ||
        !bind_nullable_varchar (statement, 9, record->bcc, error) ||
        !bind_nullable_varchar (statement, 10, record->date_raw, error) ||
        !bind_nullable_int64 (statement, 11, has_date_unix_us, date_unix_us,
        error) ||
        !bind_nullable_uint64 (statement, 12, has_message_id_span,
        record->message_id_span_start, error) ||
        !bind_nullable_uint64 (statement, 13, has_message_id_span,
        record->message_id_span_end, error) ||
        !bind_nullable_uint64 (statement, 14, has_subject_span,
        record->subject_span_start, error) ||
        !bind_nullable_uint64 (statement, 15, has_subject_span,
        record->subject_span_end, error) ||
        !bind_uint64 (statement, 16, record->journal_offset, error) ||
        !bind_uint64 (statement, 17, record->journal_sequence, error) ||
        !materializer_execute_prepared (statement, error))
        return FALSE;

    duckdb_destroy_prepare (&statement);
    if (!materializer_prepare (self,
        "SELECT COUNT(*) FROM message_headers WHERE message_id = ? "
        "AND rfc_message_id IS NOT DISTINCT FROM ? "
        "AND duplicate_message_id_count = ? "
        "AND subject IS NOT DISTINCT FROM ? "
        "AND from_addr IS NOT DISTINCT FROM ? "
        "AND sender_domain IS NOT DISTINCT FROM ? "
        "AND to_addr IS NOT DISTINCT FROM ? "
        "AND cc_addr IS NOT DISTINCT FROM ? "
        "AND bcc_addr IS NOT DISTINCT FROM ? "
        "AND date_raw IS NOT DISTINCT FROM ? "
        "AND date_unix_us IS NOT DISTINCT FROM ? "
        "AND message_id_span_start IS NOT DISTINCT FROM ? "
        "AND message_id_span_end IS NOT DISTINCT FROM ? "
        "AND subject_span_start IS NOT DISTINCT FROM ? "
        "AND subject_span_end IS NOT DISTINCT FROM ? "
        "AND journal_offset = ? AND journal_sequence = ?;",
        &statement, error) ||
        !bind_varchar (statement, 1, message_id, error) ||
        !bind_nullable_varchar (statement, 2, record->rfc_message_id, error) ||
        !bind_uint64 (statement, 3, record->duplicate_message_id_count,
        error) ||
        !bind_nullable_varchar (statement, 4, record->subject, error) ||
        !bind_nullable_varchar (statement, 5, record->from, error) ||
        !bind_nullable_varchar (statement, 6, sender_domain, error) ||
        !bind_nullable_varchar (statement, 7, record->to, error) ||
        !bind_nullable_varchar (statement, 8, record->cc, error) ||
        !bind_nullable_varchar (statement, 9, record->bcc, error) ||
        !bind_nullable_varchar (statement, 10, record->date_raw, error) ||
        !bind_nullable_int64 (statement, 11, has_date_unix_us, date_unix_us,
        error) ||
        !bind_nullable_uint64 (statement, 12, has_message_id_span,
        record->message_id_span_start, error) ||
        !bind_nullable_uint64 (statement, 13, has_message_id_span,
        record->message_id_span_end, error) ||
        !bind_nullable_uint64 (statement, 14, has_subject_span,
        record->subject_span_start, error) ||
        !bind_nullable_uint64 (statement, 15, has_subject_span,
        record->subject_span_end, error) ||
        !bind_uint64 (statement, 16, record->journal_offset, error) ||
        !bind_uint64 (statement, 17, record->journal_sequence, error) ||
        !materializer_count_prepared (statement, &count, error))
        return FALSE;

    if (count == 1)
        return TRUE;

    g_set_error (error,
        G_IO_ERROR,
        G_IO_ERROR_INVALID_DATA,
        "message headers for %s do not match requested materialized state",
        message_id);
    return FALSE;
}

static gboolean
materializer_ensure_membership_exact (WyreboxDeliveryMaterializer *self,
    const gchar *account_id, const gchar *mailbox_id,
    const gchar *message_id, const gchar *membership_id,
    const WyreboxDeliveryProjectionRecord *record, gboolean *out_exists,
    GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    guint64 count = 0;

    if (!materializer_prepare (self,
        "SELECT COUNT(*) FROM mailbox_memberships "
        "WHERE membership_id = ?;", &statement, error) ||
        !bind_varchar (statement, 1, membership_id, error) ||
        !materializer_count_prepared (statement, &count, error))
        return FALSE;

    if (count == 0) {
        *out_exists = FALSE;
        return TRUE;
    }

    duckdb_destroy_prepare (&statement);
    if (!materializer_prepare (self,
        "SELECT COUNT(*) FROM mailbox_memberships "
        "WHERE membership_id = ? AND account_id = ? AND mailbox_id = ? "
        "AND message_id = ? AND internal_date_unix_us = ? "
        "AND journal_offset = ? AND journal_sequence = ? "
        "AND (is_visible = TRUE OR expunged_journal_sequence > ?) "
        "AND uid >= 1;", &statement, error) ||
        !bind_varchar (statement, 1, membership_id, error) ||
        !bind_varchar (statement, 2, account_id, error) ||
        !bind_varchar (statement, 3, mailbox_id, error) ||
        !bind_varchar (statement, 4, message_id, error) ||
        !bind_uint64 (statement, 5, record->internal_date_unix_us, error) ||
        !bind_uint64 (statement, 6, record->journal_offset, error) ||
        !bind_uint64 (statement, 7, record->journal_sequence, error) ||
        !bind_uint64 (statement, 8, record->journal_sequence, error) ||
        !materializer_count_prepared (statement, &count, error))
        return FALSE;

    if (count == 1) {
        *out_exists = TRUE;
        return TRUE;
    }

    g_set_error (error,
        G_IO_ERROR,
        G_IO_ERROR_INVALID_DATA,
        "membership %s does not match requested materialized state",
        membership_id);
    return FALSE;
}

static gboolean
materializer_insert_membership (WyreboxDeliveryMaterializer *self,
    const gchar *account_id, const gchar *mailbox_id,
    const gchar *message_id, const gchar *membership_id,
    const WyreboxDeliveryProjectionRecord *record, guint64 uid, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;

    return materializer_prepare (self,
               "INSERT INTO mailbox_memberships ("
               "membership_id, account_id, mailbox_id, message_id, uid, "
               "internal_date_unix_us, journal_offset, journal_sequence, is_visible"
               ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, TRUE);", &statement, error)
           && bind_varchar (statement, 1, membership_id, error)
           && bind_varchar (statement, 2, account_id, error)
           && bind_varchar (statement, 3, mailbox_id, error)
           && bind_varchar (statement, 4, message_id, error)
           && bind_uint64 (statement, 5, uid, error)
           && bind_uint64 (statement, 6, record->internal_date_unix_us, error)
           && bind_uint64 (statement, 7, record->journal_offset, error)
           && bind_uint64 (statement, 8, record->journal_sequence, error)
           && materializer_execute_prepared (statement, error);
}

static gboolean
materializer_update_uidnext (WyreboxDeliveryMaterializer *self,
    const gchar *account_id, const gchar *mailbox_id, guint64 uidnext,
    GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;

    return materializer_prepare (self,
               "UPDATE mailbox_uid_state SET uidnext = ? "
               "WHERE account_id = ? AND namespace_kind = 'mailbox' "
               "AND namespace_id = ?;", &statement, error)
           && bind_uint64 (statement, 1, uidnext, error)
           && bind_varchar (statement, 2, account_id, error)
           && bind_varchar (statement, 3, mailbox_id, error)
           && materializer_execute_prepared (statement, error);
}

static gboolean
materializer_save_checkpoint (WyreboxDeliveryMaterializer *self,
    guint64 journal_offset, guint64 journal_sequence, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;

    if (!materializer_prepare (self,
        "DELETE FROM materialization_checkpoint "
        "WHERE checkpoint_key = 'materialization' "
        "AND (journal_sequence < ? OR "
        "(journal_sequence = ? AND journal_offset < ?));",
        &statement, error) ||
        !bind_uint64 (statement, 1, journal_sequence, error) ||
        !bind_uint64 (statement, 2, journal_sequence, error) ||
        !bind_uint64 (statement, 3, journal_offset, error) ||
        !materializer_execute_prepared_full (statement, FALSE, error))
        return FALSE;

    duckdb_destroy_prepare (&statement);
    return materializer_prepare (self,
               "INSERT INTO materialization_checkpoint ("
               "checkpoint_key, journal_offset, journal_sequence"
               ") SELECT 'materialization', ?, ? "
               "WHERE NOT EXISTS ("
               "SELECT 1 FROM materialization_checkpoint "
               "WHERE checkpoint_key = 'materialization'" ");", &statement,
               error)
           && bind_uint64 (statement, 1, journal_offset, error)
           && bind_uint64 (statement, 2, journal_sequence, error)
           && materializer_execute_prepared_full (statement, FALSE, error);
}

static void
materializer_rollback_quietly (WyreboxDeliveryMaterializer *self)
{
    g_auto (duckdb_result) result = { 0 };

    (void)duckdb_query (self->connection, "ROLLBACK;", &result);
}

static gboolean
materializer_apply_record (WyreboxDeliveryMaterializer *self,
    const gchar *account_id, const gchar *mailbox_id,
    const WyreboxDeliveryProjectionRecord *record, guint64 *uidnext,
    GError **error)
{
    g_autofree gchar *message_id = NULL;
    g_autofree gchar *membership_id = NULL;
    gboolean exists = FALSE;

    if (record == NULL || record->object_key == NULL ||
        record->object_key[0] == '\0') {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "delivery projection record requires a non-empty object key");
        return FALSE;
    }

    message_id = g_strdup_printf ("journal:%" G_GUINT64_FORMAT ":%"
            G_GUINT64_FORMAT, record->journal_offset, record->journal_sequence);
    membership_id = g_strdup_printf ("mailbox:%s:journal:%" G_GUINT64_FORMAT
            ":%" G_GUINT64_FORMAT,
            mailbox_id, record->journal_offset, record->journal_sequence);

    if (!materializer_ensure_object (self, record, error) ||
        !materializer_ensure_message (self, account_id, message_id, record,
        error) ||
        !materializer_ensure_message_headers (self, message_id, record,
        error) ||
        !materializer_ensure_membership_exact (self, account_id, mailbox_id,
        message_id, membership_id, record, &exists, error))
        return FALSE;

    if (exists)
        return TRUE;

    if (!materializer_insert_membership (self, account_id, mailbox_id,
        message_id, membership_id, record, *uidnext, error))
        return FALSE;

    (*uidnext)++;
    return TRUE;
}

static void
wyrebox_delivery_materializer_finalize (GObject *object)
{
    WyreboxDeliveryMaterializer *self = WYREBOX_DELIVERY_MATERIALIZER (object);

    if (self->connection != NULL)
        duckdb_disconnect (&self->connection);
    if (self->database != NULL)
        duckdb_close (&self->database);
    g_clear_pointer (&self->path, g_free);

    G_OBJECT_CLASS (wyrebox_delivery_materializer_parent_class)->finalize
        (object);
}

static void
wyrebox_delivery_materializer_class_init (WyreboxDeliveryMaterializerClass
    *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);

    object_class->finalize = wyrebox_delivery_materializer_finalize;
}

static void
wyrebox_delivery_materializer_init (WyreboxDeliveryMaterializer *self)
{
}

WyreboxDeliveryMaterializer *
wyrebox_delivery_materializer_new_duckdb (const gchar *path, GError **error)
{
    g_autoptr (WyreboxDeliveryMaterializer) self = NULL;

    g_return_val_if_fail (path != NULL, NULL);
    g_return_val_if_fail (error == NULL || *error == NULL, NULL);

    self = g_object_new (WYREBOX_TYPE_DELIVERY_MATERIALIZER, NULL);
    self->path = g_strdup (path);

    if (!wyrebox_duckdb_open_shared (path, &self->database, error)) {
        g_prefix_error (error, "DuckDB delivery materializer: ");
        return NULL;
    }

    if (duckdb_connect (self->database, &self->connection) != DuckDBSuccess) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED, "DuckDB delivery materializer connect failed");
        return NULL;
    }

    return g_steal_pointer (&self);
}

gchar *
wyrebox_delivery_materializer_inbox_fallback_id (const gchar *account_id)
{
    g_return_val_if_fail (account_id != NULL, NULL);

    return g_strdup_printf ("inbox:%s", account_id);
}

void
wyrebox_delivery_materializer_mailbox_key_free (
    WyreboxDeliveryMaterializerMailboxKey *key)
{
    if (key == NULL)
        return;

    g_free (key->account_id);
    g_free (key->mailbox_id);
    g_free (key);
}

/* Lists the (account_id, id) rows that @sql selects, as mailbox keys. */
static gboolean
materializer_list_keys (WyreboxDeliveryMaterializer *self, const gchar *sql,
    const gchar *what, GPtrArray **out_keys, GError **error)
{
    g_auto (duckdb_result) result = { 0 };
    g_autoptr (GPtrArray) keys = NULL;
    idx_t rows = 0;

    if (duckdb_query (self->connection, sql, &result) != DuckDBSuccess) {
        const char *detail = duckdb_result_error (&result);

        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "DuckDB delivery materializer %s listing failed: %s", what,
            detail != NULL ? detail : "unknown DuckDB error");
        return FALSE;
    }

    keys = g_ptr_array_new_with_free_func ((GDestroyNotify)
            wyrebox_delivery_materializer_mailbox_key_free);
    rows = duckdb_row_count (&result);
    for (idx_t row = 0; row < rows; row++) {
        WyreboxDeliveryMaterializerMailboxKey *key = NULL;
        char *account_id = duckdb_value_varchar (&result, 0, row);
        char *id = duckdb_value_varchar (&result, 1, row);

        if (account_id == NULL || id == NULL) {
            duckdb_free (account_id);
            duckdb_free (id);
            g_set_error (error,
                G_IO_ERROR,
                G_IO_ERROR_INVALID_DATA,
                "%s row %" G_GUINT64_FORMAT " is malformed", what,
                (guint64)row);
            return FALSE;
        }

        key = g_new0 (WyreboxDeliveryMaterializerMailboxKey, 1);
        key->account_id = g_strdup (account_id);
        key->mailbox_id = g_strdup (id);
        duckdb_free (account_id);
        duckdb_free (id);
        g_ptr_array_add (keys, key);
    }

    *out_keys = g_steal_pointer (&keys);
    return TRUE;
}

gboolean
wyrebox_delivery_materializer_list_mailboxes (
    WyreboxDeliveryMaterializer *self, GPtrArray **out_mailboxes,
    GError **error)
{
    g_return_val_if_fail (WYREBOX_IS_DELIVERY_MATERIALIZER (self), FALSE);
    g_return_val_if_fail (out_mailboxes != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    return materializer_list_keys (self,
               "SELECT account_id, mailbox_id FROM mailboxes "
               "ORDER BY account_id, mailbox_id;", "mailbox", out_mailboxes,
               error);
}

gboolean
wyrebox_delivery_materializer_list_derived_views (
    WyreboxDeliveryMaterializer *self, GPtrArray **out_views, GError **error)
{
    g_return_val_if_fail (WYREBOX_IS_DELIVERY_MATERIALIZER (self), FALSE);
    g_return_val_if_fail (out_views != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    return materializer_list_keys (self,
               "SELECT account_id, view_id FROM derived_views "
               "ORDER BY account_id, view_id;", "derived view", out_views,
               error);
}

/*
 * Finds @account_id's INBOX the way SELECT does (#323): the row named exactly
 * INBOX, otherwise the one row whose name equals INBOX ignoring ASCII case,
 * otherwise the fallback id and name. Several case variants without an exact
 * row are ambiguous. SQL lower() also folds non-ASCII letters such as U+0130,
 * so the rows it returns are checked again in C.
 */
static gboolean
materializer_lookup_inbox (WyreboxDeliveryMaterializer *self,
    const gchar *account_id, gchar **out_mailbox_id, gchar **out_imap_name,
    GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    g_auto (duckdb_result) result = { 0 };
    g_autoptr (GPtrArray) ids = g_ptr_array_new_with_free_func (g_free);
    g_autoptr (GPtrArray) names = g_ptr_array_new_with_free_func (g_free);

    if (!materializer_prepare (self,
        "SELECT mailbox_id, imap_name FROM mailboxes WHERE account_id = ? "
        "AND lower(imap_name) = 'inbox' ORDER BY mailbox_id;", &statement,
        error) ||
        !bind_varchar (statement, 1, account_id, error))
        return FALSE;

    if (duckdb_execute_prepared (statement, &result) != DuckDBSuccess) {
        const char *detail = duckdb_result_error (&result);

        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "DuckDB delivery materializer INBOX lookup failed: %s",
            detail != NULL ? detail : "unknown DuckDB error");
        return FALSE;
    }

    for (idx_t row = 0; row < duckdb_row_count (&result); row++) {
        char *id = duckdb_value_varchar (&result, 0, row);
        char *name = duckdb_value_varchar (&result, 1, row);
        gboolean malformed = id == NULL || name == NULL;

        if (!malformed && g_ascii_strcasecmp (name, "INBOX") == 0) {
            g_ptr_array_add (ids, g_strdup (id));
            g_ptr_array_add (names, g_strdup (name));
        }
        duckdb_free (id);
        duckdb_free (name);
        if (malformed) {
            g_set_error (error,
                G_IO_ERROR,
                G_IO_ERROR_INVALID_DATA,
                "INBOX mailbox for %s is malformed", account_id);
            return FALSE;
        }
    }

    for (guint i = 0; ids->len > 1 && i < names->len; i++) {
        if (strcmp (g_ptr_array_index (names, i), "INBOX") == 0) {
            g_ptr_array_add (ids, g_ptr_array_steal_index (ids, i));
            g_ptr_array_add (names, g_ptr_array_steal_index (names, i));
            g_ptr_array_remove_range (ids, 0, ids->len - 1);
            g_ptr_array_remove_range (names, 0, names->len - 1);
        }
    }

    if (ids->len > 1) {
        g_autoptr (GString) rows = g_string_new (NULL);

        for (guint i = 0; i < ids->len; i++)
            g_string_append_printf (rows, "%s%s (%s)", i > 0 ? ", " : "",
                (const gchar *)g_ptr_array_index (ids, i),
                (const gchar *)g_ptr_array_index (names, i));
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "account %s has %u INBOX mailboxes whose names differ only in "
            "case: %s", account_id, ids->len, rows->str);
        return FALSE;
    }

    if (ids->len == 0) {
        *out_mailbox_id =
            wyrebox_delivery_materializer_inbox_fallback_id (account_id);
        if (out_imap_name != NULL)
            *out_imap_name = g_strdup ("INBOX");
        return TRUE;
    }

    *out_mailbox_id = g_ptr_array_steal_index (ids, 0);
    if (out_imap_name != NULL)
        *out_imap_name = g_ptr_array_steal_index (names, 0);
    return TRUE;
}

gboolean
wyrebox_delivery_materializer_resolve_inbox_id (
    WyreboxDeliveryMaterializer *self, const gchar *account_id,
    gchar **out_mailbox_id, GError **error)
{
    g_return_val_if_fail (WYREBOX_IS_DELIVERY_MATERIALIZER (self), FALSE);
    g_return_val_if_fail (account_id != NULL, FALSE);
    g_return_val_if_fail (out_mailbox_id != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    return materializer_lookup_inbox (self, account_id, out_mailbox_id, NULL,
               error);
}

static gboolean
materializer_apply_in_transaction (WyreboxDeliveryMaterializer *self,
    const gchar *account_id, const gchar *mailbox_id, const gchar *imap_name,
    const WyreboxDeliveryProjectionList *projection,
    gboolean advance_checkpoint, GError **error)
{
    guint64 uidnext = 0;

    if (!materializer_insert_account (self, account_id, error) ||
        !materializer_ensure_mailbox (self, account_id, mailbox_id, imap_name,
        error) ||
        !materializer_insert_uid_state (self, account_id, mailbox_id, error) ||
        !materializer_select_uidnext (self, account_id, mailbox_id, &uidnext,
        error))
        return FALSE;

    for (guint i = 0; i < projection->records->len; i++) {
        const WyreboxDeliveryProjectionRecord *record =
            g_ptr_array_index (projection->records, i);

        if (!materializer_apply_record (self, account_id, mailbox_id, record,
            &uidnext, error))
            return FALSE;
    }

    if (!materializer_update_uidnext (self, account_id, mailbox_id, uidnext,
        error))
        return FALSE;

    if (advance_checkpoint && projection->records->len > 0) {
        const WyreboxDeliveryProjectionRecord *last_record =
            g_ptr_array_index (projection->records,
                projection->records->len - 1);

        if (!materializer_save_checkpoint (self, last_record->journal_offset,
            last_record->journal_sequence, error))
            return FALSE;
    }

    return materializer_query (self, "COMMIT;", error);
}

gboolean
wyrebox_delivery_materializer_apply_to_mailbox (WyreboxDeliveryMaterializer
    *self, const gchar *account_id, const gchar *mailbox_id,
    const gchar *imap_name, const WyreboxDeliveryProjectionList *projection,
    GError **error)
{
    g_return_val_if_fail (WYREBOX_IS_DELIVERY_MATERIALIZER (self), FALSE);
    g_return_val_if_fail (account_id != NULL, FALSE);
    g_return_val_if_fail (mailbox_id != NULL, FALSE);
    g_return_val_if_fail (imap_name != NULL, FALSE);
    g_return_val_if_fail (projection != NULL, FALSE);
    g_return_val_if_fail (projection->records != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    if (!materializer_query (self, "BEGIN TRANSACTION;", error))
        return FALSE;

    if (!materializer_apply_in_transaction (self, account_id, mailbox_id,
        imap_name, projection, TRUE, error)) {
        materializer_rollback_quietly (self);
        return FALSE;
    }

    return TRUE;
}

gboolean
wyrebox_delivery_materializer_apply_to_inbox (WyreboxDeliveryMaterializer
    *self, const gchar *account_id,
    const WyreboxDeliveryProjectionList *projection, GError **error)
{
    return wyrebox_delivery_materializer_apply_to_inbox_full (self, account_id,
               projection, TRUE, error);
}

gboolean
wyrebox_delivery_materializer_apply_to_inbox_full (WyreboxDeliveryMaterializer
    *self, const gchar *account_id,
    const WyreboxDeliveryProjectionList *projection,
    gboolean advance_checkpoint, GError **error)
{
    g_autofree gchar *mailbox_id = NULL;
    g_autofree gchar *imap_name = NULL;

    g_return_val_if_fail (WYREBOX_IS_DELIVERY_MATERIALIZER (self), FALSE);
    g_return_val_if_fail (account_id != NULL, FALSE);
    g_return_val_if_fail (projection != NULL, FALSE);
    g_return_val_if_fail (projection->records != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    if (!materializer_query (self, "BEGIN TRANSACTION;", error))
        return FALSE;

    /* An existing INBOX keeps its stored name; it is never renamed. */
    if (!materializer_lookup_inbox (self, account_id, &mailbox_id, &imap_name,
        error) ||
        !materializer_apply_in_transaction (self, account_id, mailbox_id,
        imap_name, projection, advance_checkpoint, error)) {
        materializer_rollback_quietly (self);
        return FALSE;
    }

    return TRUE;
}

static gboolean
materializer_resolve_flag_target (WyreboxDeliveryMaterializer *self,
    const WyreboxFlagChangedPayload *payload, guint64 uid,
    gchar **out_membership_id, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    g_auto (duckdb_result) result = { 0 };
    char *value = NULL;

    if (!materializer_prepare (self,
        "SELECT mm.membership_id FROM mailbox_memberships mm "
        "JOIN mailbox_uid_state mus ON mus.account_id = mm.account_id "
        "AND mus.namespace_kind = 'mailbox' "
        "AND mus.namespace_id = mm.mailbox_id "
        "WHERE mm.account_id = ? AND mm.mailbox_id = ? AND mm.uid = ? "
        "AND mus.uidvalidity = ?;", &statement, error) ||
        !bind_varchar (statement, 1, payload->account_id, error) ||
        !bind_varchar (statement, 2, payload->mailbox_id, error) ||
        !bind_uint64 (statement, 3, uid, error) ||
        !bind_uint64 (statement, 4, payload->uidvalidity, error))
        return FALSE;

    if (duckdb_execute_prepared (statement, &result) != DuckDBSuccess) {
        const char *detail = duckdb_result_error (&result);

        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "DuckDB delivery materializer flag target lookup failed: %s",
            detail != NULL ? detail : "unknown DuckDB error");
        return FALSE;
    }

    if (duckdb_row_count (&result) == 1)
        value = duckdb_value_varchar (&result, 0, 0);
    if (value == NULL) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "flag change target %s/%s UIDVALIDITY %" G_GUINT64_FORMAT
            " UID %" G_GUINT64_FORMAT " is not materialized",
            payload->account_id, payload->mailbox_id, payload->uidvalidity,
            uid);
        return FALSE;
    }

    *out_membership_id = g_strdup (value);
    duckdb_free (value);
    return TRUE;
}

typedef struct
{
    const gchar *table;
    const gchar *name_column;
} FlagTable;

static const FlagTable flag_tables[] = {
    {"message_flags", "flag_name"},
    {"message_keywords", "keyword_name"},
};

static gboolean
materializer_load_flag_names (WyreboxDeliveryMaterializer *self,
    const FlagTable *table, const gchar *membership_id,
    GHashTable *out_names, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    g_auto (duckdb_result) result = { 0 };
    g_autofree gchar *sql = NULL;

    sql = g_strdup_printf ("SELECT %s FROM %s WHERE membership_id = ?;",
            table->name_column, table->table);
    if (!materializer_prepare (self, sql, &statement, error) ||
        !bind_varchar (statement, 1, membership_id, error))
        return FALSE;

    if (duckdb_execute_prepared (statement, &result) != DuckDBSuccess) {
        const char *detail = duckdb_result_error (&result);

        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "DuckDB delivery materializer %s select failed: %s",
            table->table, detail != NULL ? detail : "unknown DuckDB error");
        return FALSE;
    }

    for (idx_t row = 0; row < duckdb_row_count (&result); row++) {
        char *value = duckdb_value_varchar (&result, 0, row);

        if (value == NULL) {
            g_set_error (error,
                G_IO_ERROR,
                G_IO_ERROR_INVALID_DATA,
                "%s row for %s is malformed", table->table, membership_id);
            return FALSE;
        }

        g_hash_table_add (out_names, g_strdup (value));
        duckdb_free (value);
    }

    return TRUE;
}

static gboolean
materializer_delete_flag_name (WyreboxDeliveryMaterializer *self,
    const FlagTable *table, const gchar *membership_id, const gchar *name,
    GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    g_autofree gchar *sql = NULL;

    sql = g_strdup_printf ("DELETE FROM %s WHERE membership_id = ? "
            "AND %s = ?;", table->table, table->name_column);
    return materializer_prepare (self, sql, &statement, error)
           && bind_varchar (statement, 1, membership_id, error)
           && bind_varchar (statement, 2, name, error)
           && materializer_execute_prepared (statement, error);
}

static gboolean
materializer_insert_flag_name (WyreboxDeliveryMaterializer *self,
    const FlagTable *table, const gchar *account_id, const gchar *mailbox_id,
    const gchar *membership_id, const gchar *name, guint64 journal_offset,
    guint64 journal_sequence, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    g_autofree gchar *sql = NULL;

    sql = g_strdup_printf ("INSERT INTO %s (membership_id, account_id, "
            "mailbox_id, %s, journal_offset, journal_sequence) "
            "VALUES (?, ?, ?, ?, ?, ?);", table->table, table->name_column);
    return materializer_prepare (self, sql, &statement, error)
           && bind_varchar (statement, 1, membership_id, error)
           && bind_varchar (statement, 2, account_id, error)
           && bind_varchar (statement, 3, mailbox_id, error)
           && bind_varchar (statement, 4, name, error)
           && bind_uint64 (statement, 5, journal_offset, error)
           && bind_uint64 (statement, 6, journal_sequence, error)
           && materializer_execute_prepared (statement, error);
}

static gboolean
strv_has (char **values, const gchar *name, gboolean casefold)
{
    if (values == NULL)
        return FALSE;

    if (!casefold)
        return g_strv_contains ((const gchar *const *)values, name);

    for (gsize i = 0; values[i] != NULL; i++) {
        if (wyrebox_daemon_user_keyword_equal (values[i], name))
            return TRUE;
    }

    return FALSE;
}

/*
 * Rows are only inserted for names that are absent and only deleted for names
 * that are present, so a name is never deleted and re-inserted in one
 * transaction. User keywords match ASCII case-insensitively and keep the
 * first stored spelling.
 */
static gboolean
materializer_apply_flag_table (WyreboxDeliveryMaterializer *self,
    const FlagTable *table, const WyreboxFlagChangedPayload *payload,
    char **names, const gchar *membership_id, guint64 journal_offset,
    guint64 journal_sequence, GError **error)
{
    g_autoptr (GHashTable) current = NULL;
    GHashTableIter iter;
    gpointer key = NULL;
    gboolean casefold = g_strcmp0 (table->table, "message_keywords") == 0;

    if (casefold) {
        current = g_hash_table_new_full (wyrebox_daemon_user_keyword_hash,
                wyrebox_daemon_user_keyword_equal, g_free, NULL);
    } else {
        current = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                NULL);
    }
    if (!materializer_load_flag_names (self, table, membership_id, current,
        error))
        return FALSE;

    if (payload->mode == WYREBOX_FLAG_CHANGED_MODE_REPLACE) {
        g_hash_table_iter_init (&iter, current);
        while (g_hash_table_iter_next (&iter, &key, NULL)) {
            if (!strv_has (names, key, casefold) &&
                !materializer_delete_flag_name (self, table, membership_id,
                key, error))
                return FALSE;
        }
    }

    for (gsize i = 0; names != NULL && names[i] != NULL; i++) {
        gpointer stored = g_hash_table_lookup (current, names[i]);
        gboolean present = stored != NULL;

        if (payload->mode == WYREBOX_FLAG_CHANGED_MODE_CLEAR) {
            if (present && !materializer_delete_flag_name (self, table,
                membership_id, stored, error))
                return FALSE;
        } else if (!present && !materializer_insert_flag_name (self, table,
            payload->account_id, payload->mailbox_id, membership_id, names[i],
            journal_offset, journal_sequence, error)) {
            return FALSE;
        }
    }

    return TRUE;
}

gboolean
wyrebox_delivery_materializer_apply_flag_change (WyreboxDeliveryMaterializer
    *self, const WyreboxFlagChangedPayload *payload, guint64 journal_offset,
    guint64 journal_sequence, gboolean advance_checkpoint, GError **error)
{
    const guint64 *uids = NULL;
    gsize n_uids = 0;

    g_return_val_if_fail (WYREBOX_IS_DELIVERY_MATERIALIZER (self), FALSE);
    g_return_val_if_fail (payload != NULL, FALSE);
    g_return_val_if_fail (payload->account_id != NULL, FALSE);
    g_return_val_if_fail (payload->mailbox_id != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    if (payload->n_uids > 0) {
        uids = payload->uids;
        n_uids = payload->n_uids;
    } else {
        uids = &payload->uid;
        n_uids = 1;
    }

    if (!materializer_query (self, "BEGIN TRANSACTION;", error))
        return FALSE;

    for (gsize i = 0; i < n_uids; i++) {
        g_autofree gchar *membership_id = NULL;

        if (!materializer_resolve_flag_target (self, payload, uids[i],
            &membership_id, error) ||
            !materializer_apply_flag_table (self, &flag_tables[0], payload,
            payload->system_flags, membership_id, journal_offset,
            journal_sequence, error) ||
            !materializer_apply_flag_table (self, &flag_tables[1], payload,
            payload->user_keywords, membership_id, journal_offset,
            journal_sequence, error)) {
            materializer_rollback_quietly (self);
            return FALSE;
        }
    }

    if ((advance_checkpoint && !materializer_save_checkpoint (self,
        journal_offset, journal_sequence, error)) ||
        !materializer_query (self, "COMMIT;", error)) {
        materializer_rollback_quietly (self);
        return FALSE;
    }

    return TRUE;
}

static gboolean
materializer_tombstone_membership_uid (WyreboxDeliveryMaterializer *self,
    const gchar *account_id, const gchar *mailbox_id, guint64 uidvalidity,
    guint64 uid, guint64 journal_offset, guint64 journal_sequence,
    GError **error)
{
    g_auto (duckdb_prepared_statement) select_statement = NULL;
    g_auto (duckdb_prepared_statement) update_statement = NULL;
    g_auto (duckdb_result) result = { 0 };
    g_autofree gchar *membership_id = NULL;
    char *value = NULL;
    gboolean is_visible = FALSE;
    guint64 expunged_offset = 0;
    guint64 expunged_sequence = 0;
    gboolean has_tombstone = FALSE;

    if (!materializer_prepare (self,
        "SELECT mm.membership_id, mm.is_visible, mm.expunged_journal_offset, "
        "mm.expunged_journal_sequence "
        "FROM mailbox_memberships mm "
        "JOIN mailbox_uid_state mus ON mus.account_id = mm.account_id "
        "AND mus.namespace_kind = 'mailbox' "
        "AND mus.namespace_id = mm.mailbox_id "
        "WHERE mm.account_id = ? AND mm.mailbox_id = ? AND mm.uid = ? "
        "AND mus.uidvalidity = ?;", &select_statement, error) ||
        !bind_varchar (select_statement, 1, account_id, error) ||
        !bind_varchar (select_statement, 2, mailbox_id, error) ||
        !bind_uint64 (select_statement, 3, uid, error) ||
        !bind_uint64 (select_statement, 4, uidvalidity, error))
        return FALSE;

    if (duckdb_execute_prepared (select_statement, &result) != DuckDBSuccess) {
        const char *detail = duckdb_result_error (&result);

        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "DuckDB delivery materializer tombstone lookup failed: %s",
            detail != NULL ? detail : "unknown DuckDB error");
        return FALSE;
    }

    if (duckdb_row_count (&result) != 1) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "tombstone target %s/%s UIDVALIDITY %" G_GUINT64_FORMAT
            " UID %" G_GUINT64_FORMAT " is not materialized",
            account_id, mailbox_id, uidvalidity, uid);
        return FALSE;
    }

    value = duckdb_value_varchar (&result, 0, 0);
    if (value == NULL) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "tombstone target %s/%s UID %" G_GUINT64_FORMAT
            " has a NULL membership_id", account_id, mailbox_id, uid);
        return FALSE;
    }
    membership_id = g_strdup (value);
    duckdb_free (value);

    is_visible = duckdb_value_boolean (&result, 1, 0);
    has_tombstone = !duckdb_value_is_null (&result, 2, 0) &&
        !duckdb_value_is_null (&result, 3, 0);
    if (has_tombstone) {
        expunged_offset = duckdb_value_uint64 (&result, 2, 0);
        expunged_sequence = duckdb_value_uint64 (&result, 3, 0);
    }

    if (!is_visible) {
        if (has_tombstone && expunged_offset == journal_offset &&
            expunged_sequence == journal_sequence)
            return TRUE;

        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "tombstone target %s/%s UID %" G_GUINT64_FORMAT
            " is already tombstoned by a different journal record",
            account_id, mailbox_id, uid);
        return FALSE;
    }

    if (!materializer_prepare (self,
        "UPDATE mailbox_memberships SET is_visible = FALSE, "
        "expunged_journal_offset = ?, expunged_journal_sequence = ? "
        "WHERE membership_id = ?;", &update_statement, error) ||
        !bind_uint64 (update_statement, 1, journal_offset, error) ||
        !bind_uint64 (update_statement, 2, journal_sequence, error) ||
        !bind_varchar (update_statement, 3, membership_id, error) ||
        !materializer_execute_prepared (update_statement, error))
        return FALSE;

    return TRUE;
}

gboolean
wyrebox_delivery_materializer_apply_memberships_expunged (
    WyreboxDeliveryMaterializer *self,
    const WyreboxMembershipsExpungedPayload *payload, guint64 journal_offset,
    guint64 journal_sequence, gboolean advance_checkpoint, GError **error)
{
    g_return_val_if_fail (WYREBOX_IS_DELIVERY_MATERIALIZER (self), FALSE);
    g_return_val_if_fail (payload != NULL, FALSE);
    g_return_val_if_fail (payload->account_id != NULL, FALSE);
    g_return_val_if_fail (payload->mailbox_id != NULL, FALSE);
    g_return_val_if_fail (payload->uids != NULL, FALSE);
    g_return_val_if_fail (payload->n_uids > 0, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    if (!materializer_query (self, "BEGIN TRANSACTION;", error))
        return FALSE;

    for (gsize i = 0; i < payload->n_uids; i++) {
        if (!materializer_tombstone_membership_uid (self, payload->account_id,
            payload->mailbox_id, payload->uidvalidity, payload->uids[i],
            journal_offset, journal_sequence, error)) {
            materializer_rollback_quietly (self);
            return FALSE;
        }
    }

    if ((advance_checkpoint && !materializer_save_checkpoint (self,
        journal_offset, journal_sequence, error)) ||
        !materializer_query (self, "COMMIT;", error)) {
        materializer_rollback_quietly (self);
        return FALSE;
    }

    return TRUE;
}

/*
 * Creates the UID state of @mailbox_id with @uidvalidity when it has none and
 * requires it to have exactly @uidvalidity. @what names the mailbox role in
 * the error message.
 */
static gboolean
materializer_ensure_uid_state_validity (WyreboxDeliveryMaterializer *self,
    const gchar *account_id, const gchar *mailbox_id, guint64 uidvalidity,
    const gchar *what, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    guint64 count = 0;

    if (!materializer_prepare (self,
        "INSERT OR IGNORE INTO mailbox_uid_state ("
        "account_id, namespace_kind, namespace_id, uidnext, uidvalidity"
        ") VALUES (?, 'mailbox', ?, 1, ?);", &statement, error) ||
        !bind_varchar (statement, 1, account_id, error) ||
        !bind_varchar (statement, 2, mailbox_id, error) ||
        !bind_uint64 (statement, 3, uidvalidity, error) ||
        !materializer_execute_prepared (statement, error))
        return FALSE;

    duckdb_destroy_prepare (&statement);
    if (!materializer_prepare (self,
        "SELECT COUNT(*) FROM mailbox_uid_state "
        "WHERE account_id = ? AND namespace_kind = 'mailbox' "
        "AND namespace_id = ? AND uidvalidity = ?;", &statement, error) ||
        !bind_varchar (statement, 1, account_id, error) ||
        !bind_varchar (statement, 2, mailbox_id, error) ||
        !bind_uint64 (statement, 3, uidvalidity, error) ||
        !materializer_count_prepared (statement, &count, error))
        return FALSE;

    if (count != 1) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "%s %s/%s does not have UIDVALIDITY %" G_GUINT64_FORMAT, what,
            account_id, mailbox_id, uidvalidity);
        return FALSE;
    }

    return TRUE;
}

static gboolean
materializer_ensure_copy_destination (WyreboxDeliveryMaterializer *self,
    const WyreboxMembershipsCopiedPayload *payload, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    guint64 count = 0;

    if (!materializer_prepare (self,
        "SELECT COUNT(*) FROM mailboxes WHERE mailbox_id = ? "
        "AND account_id = ? AND is_selectable = TRUE AND is_visible = TRUE;",
        &statement, error) ||
        !bind_varchar (statement, 1, payload->dest_mailbox_id, error) ||
        !bind_varchar (statement, 2, payload->account_id, error) ||
        !materializer_count_prepared (statement, &count, error))
        return FALSE;

    if (count != 1) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "copy destination mailbox %s/%s is not materialized",
            payload->account_id, payload->dest_mailbox_id);
        return FALSE;
    }

    return materializer_ensure_uid_state_validity (self, payload->account_id,
               payload->dest_mailbox_id, payload->dest_uidvalidity,
               "copy destination", error);
}

/*
 * Returns in @out_exists whether the destination membership @membership_id
 * already exists. An existing row must match the account, mailbox, message,
 * UID, journal item and journal position exactly and be visible or
 * tombstoned by a later record; any other row fails with INVALID_DATA.
 */
static gboolean
materializer_destination_membership_exists (WyreboxDeliveryMaterializer *self,
    const gchar *account_id, const gchar *mailbox_id, const gchar *message_id,
    guint64 uid, guint64 journal_item, const gchar *membership_id,
    guint64 journal_offset, guint64 journal_sequence, gboolean *out_exists,
    GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    guint64 count = 0;

    if (!materializer_prepare (self,
        "SELECT COUNT(*) FROM mailbox_memberships "
        "WHERE membership_id = ?;", &statement, error) ||
        !bind_varchar (statement, 1, membership_id, error) ||
        !materializer_count_prepared (statement, &count, error))
        return FALSE;

    if (count == 0) {
        *out_exists = FALSE;
        return TRUE;
    }

    duckdb_destroy_prepare (&statement);
    if (!materializer_prepare (self,
        "SELECT COUNT(*) FROM mailbox_memberships "
        "WHERE membership_id = ? AND account_id = ? AND mailbox_id = ? "
        "AND message_id = ? AND uid = ? AND journal_item = ? "
        "AND journal_offset = ? AND journal_sequence = ? "
        "AND (is_visible = TRUE OR expunged_journal_sequence > ?);",
        &statement, error) ||
        !bind_varchar (statement, 1, membership_id, error) ||
        !bind_varchar (statement, 2, account_id, error) ||
        !bind_varchar (statement, 3, mailbox_id, error) ||
        !bind_varchar (statement, 4, message_id, error) ||
        !bind_uint64 (statement, 5, uid, error) ||
        !bind_uint64 (statement, 6, journal_item, error) ||
        !bind_uint64 (statement, 7, journal_offset, error) ||
        !bind_uint64 (statement, 8, journal_sequence, error) ||
        !bind_uint64 (statement, 9, journal_sequence, error) ||
        !materializer_count_prepared (statement, &count, error))
        return FALSE;

    if (count == 1) {
        *out_exists = TRUE;
        return TRUE;
    }

    g_set_error (error,
        G_IO_ERROR,
        G_IO_ERROR_INVALID_DATA,
        "membership %s does not match requested materialized state",
        membership_id);
    return FALSE;
}

static gboolean
materializer_check_copy_source (WyreboxDeliveryMaterializer *self,
    const WyreboxMembershipsCopiedPayload *payload,
    const WyreboxMembershipsCopiedItem *item, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    g_auto (duckdb_prepared_statement) view_statement = NULL;
    g_auto (duckdb_result) result = { 0 };
    char *value = NULL;
    gboolean message_matches = FALSE;

    if (!materializer_prepare (self,
        "SELECT mm.message_id, mm.is_visible "
        "FROM mailbox_memberships mm "
        "JOIN mailbox_uid_state mus ON mus.account_id = mm.account_id "
        "AND mus.namespace_kind = 'mailbox' "
        "AND mus.namespace_id = mm.mailbox_id "
        "WHERE mm.account_id = ? AND mm.mailbox_id = ? AND mm.uid = ? "
        "AND mus.uidvalidity = ?;", &statement, error) ||
        !bind_varchar (statement, 1, payload->account_id, error) ||
        !bind_varchar (statement, 2, payload->source_mailbox_id, error) ||
        !bind_uint64 (statement, 3, item->src_uid, error) ||
        !bind_uint64 (statement, 4, payload->source_uidvalidity, error))
        return FALSE;

    if (duckdb_execute_prepared (statement, &result) != DuckDBSuccess) {
        const char *detail = duckdb_result_error (&result);

        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "DuckDB delivery materializer copy source lookup failed: %s",
            detail != NULL ? detail : "unknown DuckDB error");
        return FALSE;
    }

    if (duckdb_row_count (&result) == 0) {
        /* A virtual COPY source lives in derived_view_memberships. The
         * journal payload does not repeat the namespace, so an ordinary
         * miss falls through to that table. */
        duckdb_destroy_result (&result);
        if (!materializer_prepare (self,
            "SELECT dvm.message_id, dvm.is_visible "
            "FROM derived_view_memberships dvm "
            "JOIN mailbox_uid_state mus ON mus.account_id = dvm.account_id "
            "AND mus.namespace_kind = 'derived_view' "
            "AND mus.namespace_id = dvm.view_id "
            "WHERE dvm.account_id = ? AND dvm.view_id = ? AND dvm.uid = ? "
            "AND mus.uidvalidity = ?;", &view_statement, error) ||
            !bind_varchar (view_statement, 1, payload->account_id, error) ||
            !bind_varchar (view_statement, 2, payload->source_mailbox_id,
            error) ||
            !bind_uint64 (view_statement, 3, item->src_uid, error) ||
            !bind_uint64 (view_statement, 4, payload->source_uidvalidity,
            error) ||
            duckdb_execute_prepared (view_statement, &result) !=
            DuckDBSuccess) {
            if (error != NULL && *error == NULL) {
                const char *detail = duckdb_result_error (&result);

                g_set_error (error,
                    G_IO_ERROR,
                    G_IO_ERROR_FAILED,
                    "DuckDB delivery materializer copy source lookup failed: "
                    "%s",
                    detail != NULL ? detail : "unknown DuckDB error");
            }
            return FALSE;
        }
    }

    if (duckdb_row_count (&result) != 1) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "copy source %s/%s UIDVALIDITY %" G_GUINT64_FORMAT
            " UID %" G_GUINT64_FORMAT " is not materialized",
            payload->account_id, payload->source_mailbox_id,
            payload->source_uidvalidity, item->src_uid);
        return FALSE;
    }

    value = duckdb_value_varchar (&result, 0, 0);
    message_matches = value != NULL && strcmp (value, item->message_id) == 0;
    if (value != NULL)
        duckdb_free (value);

    if (!message_matches || !duckdb_value_boolean (&result, 1, 0)) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "copy source %s/%s UID %" G_GUINT64_FORMAT
            " is not a visible membership of message %s",
            payload->account_id, payload->source_mailbox_id, item->src_uid,
            item->message_id);
        return FALSE;
    }

    return TRUE;
}

/*
 * Inserts the visible destination membership of a COPY, MOVE or APPEND with
 * the reserved @uid and raises the mailbox's UIDNEXT to at least @uid + 1. A
 * UID already owned by another membership fails with INVALID_DATA.
 */
static gboolean
materializer_insert_destination_membership (WyreboxDeliveryMaterializer *self,
    const gchar *account_id, const gchar *mailbox_id, const gchar *message_id,
    guint64 uid, guint64 internal_date_unix_us, guint64 journal_item,
    const gchar *membership_id, guint64 journal_offset,
    guint64 journal_sequence, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    guint64 count = 0;

    if (uid == G_MAXUINT64) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "destination UID %" G_GUINT64_FORMAT " leaves no UIDNEXT", uid);
        return FALSE;
    }

    if (!materializer_prepare (self,
        "SELECT COUNT(*) FROM mailbox_memberships "
        "WHERE mailbox_id = ? AND uid = ?;", &statement, error) ||
        !bind_varchar (statement, 1, mailbox_id, error) ||
        !bind_uint64 (statement, 2, uid, error) ||
        !materializer_count_prepared (statement, &count, error))
        return FALSE;

    if (count != 0) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "destination %s UID %" G_GUINT64_FORMAT
            " is already owned by another membership", mailbox_id, uid);
        return FALSE;
    }

    duckdb_destroy_prepare (&statement);
    if (!materializer_prepare (self,
        "INSERT INTO mailbox_memberships ("
        "membership_id, account_id, mailbox_id, message_id, uid, "
        "internal_date_unix_us, journal_offset, journal_sequence, "
        "journal_item, is_visible"
        ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, TRUE);", &statement, error) ||
        !bind_varchar (statement, 1, membership_id, error) ||
        !bind_varchar (statement, 2, account_id, error) ||
        !bind_varchar (statement, 3, mailbox_id, error) ||
        !bind_varchar (statement, 4, message_id, error) ||
        !bind_uint64 (statement, 5, uid, error) ||
        !bind_uint64 (statement, 6, internal_date_unix_us, error) ||
        !bind_uint64 (statement, 7, journal_offset, error) ||
        !bind_uint64 (statement, 8, journal_sequence, error) ||
        !bind_uint64 (statement, 9, journal_item, error) ||
        !materializer_execute_prepared (statement, error))
        return FALSE;

    duckdb_destroy_prepare (&statement);
    return materializer_prepare (self,
               "UPDATE mailbox_uid_state SET uidnext = GREATEST(uidnext, ?) "
               "WHERE account_id = ? AND namespace_kind = 'mailbox' "
               "AND namespace_id = ?;", &statement, error)
           && bind_uint64 (statement, 1, uid + 1, error)
           && bind_varchar (statement, 2, account_id, error)
           && bind_varchar (statement, 3, mailbox_id, error)
           && materializer_execute_prepared (statement, error);
}

static gboolean
materializer_insert_copy_membership (WyreboxDeliveryMaterializer *self,
    const WyreboxMembershipsCopiedPayload *payload,
    const WyreboxMembershipsCopiedItem *item, guint64 journal_item,
    const gchar *membership_id, guint64 journal_offset,
    guint64 journal_sequence, GError **error)
{
    return materializer_insert_destination_membership (self,
               payload->account_id, payload->dest_mailbox_id,
               item->message_id, item->dst_uid, item->internal_date_unix_us,
               journal_item, membership_id, journal_offset, journal_sequence,
               error);
}

static gboolean
materializer_insert_copy_flags (WyreboxDeliveryMaterializer *self,
    const WyreboxMembershipsCopiedPayload *payload,
    const WyreboxMembershipsCopiedItem *item, const gchar *membership_id,
    guint64 journal_offset, guint64 journal_sequence, GError **error)
{
    char **const names[] = { item->system_flags, item->user_keywords };

    for (gsize t = 0; t < G_N_ELEMENTS (flag_tables); t++) {
        for (gsize i = 0; names[t] != NULL && names[t][i] != NULL; i++) {
            if (!materializer_insert_flag_name (self, &flag_tables[t],
                payload->account_id, payload->dest_mailbox_id, membership_id,
                names[t][i], journal_offset, journal_sequence, error))
                return FALSE;
        }
    }

    return TRUE;
}

static gboolean
materializer_apply_copy_item (WyreboxDeliveryMaterializer *self,
    const WyreboxMembershipsCopiedPayload *payload, guint64 journal_item,
    gboolean tombstone_source, guint64 journal_offset,
    guint64 journal_sequence, GError **error)
{
    const WyreboxMembershipsCopiedItem *item = &payload->items[journal_item];
    g_autofree gchar *membership_id = NULL;
    gboolean exists = FALSE;

    membership_id = g_strdup_printf ("mailbox:%s:journal:%" G_GUINT64_FORMAT
            ":%" G_GUINT64_FORMAT ":%" G_GUINT64_FORMAT,
            payload->dest_mailbox_id, journal_offset, journal_sequence,
            journal_item);

    if (!materializer_destination_membership_exists (self,
        payload->account_id, payload->dest_mailbox_id, item->message_id,
        item->dst_uid, journal_item, membership_id, journal_offset,
        journal_sequence, &exists, error))
        return FALSE;

    if (!exists &&
        (!materializer_check_copy_source (self, payload, item, error) ||
        !materializer_insert_copy_membership (self, payload, item,
        journal_item, membership_id, journal_offset, journal_sequence,
        error) ||
        !materializer_insert_copy_flags (self, payload, item, membership_id,
        journal_offset, journal_sequence, error)))
        return FALSE;

    return !tombstone_source ||
           materializer_tombstone_membership_uid (self, payload->account_id,
               payload->source_mailbox_id, payload->source_uidvalidity,
               item->src_uid, journal_offset, journal_sequence, error);
}

static gboolean
materializer_apply_memberships_copied (WyreboxDeliveryMaterializer *self,
    const WyreboxMembershipsCopiedPayload *payload, gboolean tombstone_sources,
    guint64 journal_offset, guint64 journal_sequence,
    gboolean advance_checkpoint, GError **error)
{
    g_return_val_if_fail (WYREBOX_IS_DELIVERY_MATERIALIZER (self), FALSE);
    g_return_val_if_fail (payload != NULL, FALSE);
    g_return_val_if_fail (payload->account_id != NULL, FALSE);
    g_return_val_if_fail (payload->source_mailbox_id != NULL, FALSE);
    g_return_val_if_fail (payload->dest_mailbox_id != NULL, FALSE);
    g_return_val_if_fail (payload->items != NULL, FALSE);
    g_return_val_if_fail (payload->n_items > 0, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    if (!materializer_query (self, "BEGIN TRANSACTION;", error))
        return FALSE;

    if (!materializer_ensure_copy_destination (self, payload, error)) {
        materializer_rollback_quietly (self);
        return FALSE;
    }

    for (gsize i = 0; i < payload->n_items; i++) {
        if (!materializer_apply_copy_item (self, payload, i, tombstone_sources,
            journal_offset, journal_sequence, error)) {
            materializer_rollback_quietly (self);
            return FALSE;
        }
    }

    if ((advance_checkpoint && !materializer_save_checkpoint (self,
        journal_offset, journal_sequence, error)) ||
        !materializer_query (self, "COMMIT;", error)) {
        materializer_rollback_quietly (self);
        return FALSE;
    }

    return TRUE;
}

gboolean
wyrebox_delivery_materializer_apply_memberships_copied (
    WyreboxDeliveryMaterializer *self,
    const WyreboxMembershipsCopiedPayload *payload, guint64 journal_offset,
    guint64 journal_sequence, gboolean advance_checkpoint, GError **error)
{
    return materializer_apply_memberships_copied (self, payload, FALSE,
               journal_offset, journal_sequence, advance_checkpoint, error);
}

gboolean
wyrebox_delivery_materializer_apply_memberships_moved (
    WyreboxDeliveryMaterializer *self,
    const WyreboxMembershipsCopiedPayload *payload, guint64 journal_offset,
    guint64 journal_sequence, gboolean advance_checkpoint, GError **error)
{
    return materializer_apply_memberships_copied (self, payload, TRUE,
               journal_offset, journal_sequence, advance_checkpoint, error);
}

/*
 * Makes sure the ordinary destination mailbox of an APPEND exists. An
 * unmaterialized INBOX ("inbox:<account>") is created like a delivery would
 * create it. Any other missing mailbox fails; an APPEND never creates one.
 */
static gboolean
materializer_ensure_append_destination (WyreboxDeliveryMaterializer *self,
    const WyreboxMessageAppendedPayload *payload, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    g_autofree gchar *inbox_id = NULL;
    guint64 count = 0;

    if (!materializer_insert_account (self, payload->account_id, error))
        return FALSE;

    if (!materializer_prepare (self,
        "SELECT COUNT(*) FROM mailboxes WHERE mailbox_id = ? "
        "AND account_id = ? AND is_selectable = TRUE AND is_visible = TRUE;",
        &statement, error) ||
        !bind_varchar (statement, 1, payload->mailbox_id, error) ||
        !bind_varchar (statement, 2, payload->account_id, error) ||
        !materializer_count_prepared (statement, &count, error))
        return FALSE;

    if (count != 1) {
        inbox_id = wyrebox_delivery_materializer_inbox_fallback_id (
            payload->account_id);
        if (strcmp (payload->mailbox_id, inbox_id) != 0) {
            g_set_error (error,
                G_IO_ERROR,
                G_IO_ERROR_INVALID_DATA,
                "append destination mailbox %s/%s is not materialized",
                payload->account_id, payload->mailbox_id);
            return FALSE;
        }

        g_clear_pointer (&inbox_id, g_free);
        if (!materializer_lookup_inbox (self, payload->account_id, &inbox_id,
            NULL, error))
            return FALSE;
        if (strcmp (payload->mailbox_id, inbox_id) != 0) {
            g_set_error (error,
                G_IO_ERROR,
                G_IO_ERROR_INVALID_DATA,
                "append destination %s/%s is not the account's INBOX %s",
                payload->account_id, payload->mailbox_id, inbox_id);
            return FALSE;
        }

        if (!materializer_ensure_mailbox (self, payload->account_id,
            payload->mailbox_id, "INBOX", error))
            return FALSE;
    }

    return materializer_ensure_uid_state_validity (self, payload->account_id,
               payload->mailbox_id, payload->uidvalidity, "append destination",
               error);
}

static gboolean
materializer_insert_append_flags (WyreboxDeliveryMaterializer *self,
    const WyreboxMessageAppendedPayload *payload, const gchar *membership_id,
    guint64 journal_offset, guint64 journal_sequence, GError **error)
{
    char **const names[] = { payload->system_flags, payload->user_keywords };

    for (gsize t = 0; t < G_N_ELEMENTS (flag_tables); t++) {
        for (gsize i = 0; names[t] != NULL && names[t][i] != NULL; i++) {
            if (!materializer_insert_flag_name (self, &flag_tables[t],
                payload->account_id, payload->mailbox_id, membership_id,
                names[t][i], journal_offset, journal_sequence, error))
                return FALSE;
        }
    }

    return TRUE;
}

static gboolean
materializer_apply_append (WyreboxDeliveryMaterializer *self,
    const WyreboxMessageAppendedPayload *payload, guint64 journal_offset,
    guint64 journal_sequence, GError **error)
{
    /* Borrowed views of @payload; never cleared. */
    WyreboxDeliveryProjectionRecord record = {
        .journal_offset = journal_offset,
        .journal_sequence = journal_sequence,
        .object_key = payload->object_key,
        .size_bytes = payload->size_bytes,
        .internal_date_unix_us = payload->internal_date_unix_us,
        .duplicate_message_id_count = payload->duplicate_message_id_count,
        .rfc_message_id = payload->message_id,
        .subject = payload->subject,
        .from = payload->from,
        .to = payload->to,
        .cc = payload->cc,
        .bcc = payload->bcc,
        .date_raw = payload->date,
        .message_id_span_valid = payload->message_id_span_valid,
        .message_id_span_start = payload->message_id_span_start,
        .message_id_span_end = payload->message_id_span_end,
        .subject_span_valid = payload->subject_span_valid,
        .subject_span_start = payload->subject_span_start,
        .subject_span_end = payload->subject_span_end,
    };
    g_autofree gchar *message_id = NULL;
    g_autofree gchar *membership_id = NULL;
    gboolean exists = FALSE;

    message_id = g_strdup_printf ("journal:%" G_GUINT64_FORMAT ":%"
            G_GUINT64_FORMAT, journal_offset, journal_sequence);
    membership_id = g_strdup_printf ("mailbox:%s:journal:%" G_GUINT64_FORMAT
            ":%" G_GUINT64_FORMAT ":0",
            payload->mailbox_id, journal_offset, journal_sequence);

    if (!materializer_ensure_append_destination (self, payload, error) ||
        !materializer_ensure_object (self, &record, error) ||
        !materializer_ensure_message (self, payload->account_id, message_id,
        &record, error) ||
        !materializer_ensure_message_headers (self, message_id, &record,
        error) ||
        !materializer_destination_membership_exists (self,
        payload->account_id, payload->mailbox_id, message_id, payload->uid, 0,
        membership_id, journal_offset, journal_sequence, &exists, error))
        return FALSE;

    if (exists)
        return TRUE;

    return materializer_insert_destination_membership (self,
               payload->account_id, payload->mailbox_id, message_id,
               payload->uid, payload->internal_date_unix_us, 0, membership_id,
               journal_offset, journal_sequence, error) &&
           materializer_insert_append_flags (self, payload, membership_id,
               journal_offset, journal_sequence, error);
}

gboolean
wyrebox_delivery_materializer_apply_message_appended (
    WyreboxDeliveryMaterializer *self,
    const WyreboxMessageAppendedPayload *payload, guint64 journal_offset,
    guint64 journal_sequence, gboolean advance_checkpoint, GError **error)
{
    g_return_val_if_fail (WYREBOX_IS_DELIVERY_MATERIALIZER (self), FALSE);
    g_return_val_if_fail (payload != NULL, FALSE);
    g_return_val_if_fail (payload->account_id != NULL, FALSE);
    g_return_val_if_fail (payload->mailbox_id != NULL, FALSE);
    g_return_val_if_fail (payload->object_key != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    if (!materializer_query (self, "BEGIN TRANSACTION;", error))
        return FALSE;

    if (!materializer_apply_append (self, payload, journal_offset,
        journal_sequence, error) ||
        (advance_checkpoint && !materializer_save_checkpoint (self,
        journal_offset, journal_sequence, error)) ||
        !materializer_query (self, "COMMIT;", error)) {
        materializer_rollback_quietly (self);
        return FALSE;
    }

    return TRUE;
}

static void
append_json_string (GString *json, const gchar *value)
{
    g_string_append_c (json, '"');
    for (const guchar *cursor = (const guchar *)value; *cursor != '\0';
        cursor++) {
        switch (*cursor) {
        case '"':
            g_string_append (json, "\\\"");
            break;
        case '\\':
            g_string_append (json, "\\\\");
            break;
        case '\b':
            g_string_append (json, "\\b");
            break;
        case '\f':
            g_string_append (json, "\\f");
            break;
        case '\n':
            g_string_append (json, "\\n");
            break;
        case '\r':
            g_string_append (json, "\\r");
            break;
        case '\t':
            g_string_append (json, "\\t");
            break;
        default:
            if (*cursor < 0x20)
                g_string_append_printf (json, "\\u%04x", *cursor);
            else
                g_string_append_c (json, (gchar)*cursor);
            break;
        }
    }
    g_string_append_c (json, '"');
}

static gchar *
fact_arguments_to_json (char **arguments)
{
    GString *json = g_string_new ("[");

    for (guint i = 0; arguments != NULL && arguments[i] != NULL; i++) {
        if (i > 0)
            g_string_append_c (json, ',');
        append_json_string (json, arguments[i]);
    }
    g_string_append_c (json, ']');

    return g_string_free (json, FALSE);
}

static void
append_fact_identity_component (GChecksum *checksum, const gchar *value)
{
    g_autofree gchar *length = g_strdup_printf ("%" G_GSIZE_FORMAT ":",
            strlen (value));

    g_checksum_update (checksum, (const guchar *)length, -1);
    g_checksum_update (checksum, (const guchar *)value, -1);
}

static gchar *
build_fact_id (const gchar *source, const gchar *predicate, char **arguments)
{
    g_autoptr (GChecksum) checksum = g_checksum_new (G_CHECKSUM_SHA256);

    append_fact_identity_component (checksum, predicate);
    append_fact_identity_component (checksum, source);
    for (guint i = 0; arguments != NULL && arguments[i] != NULL; i++)
        append_fact_identity_component (checksum, arguments[i]);

    return g_strdup_printf ("fact:%s", g_checksum_get_string (checksum));
}

static gboolean
materializer_insert_fact (WyreboxDeliveryMaterializer *self,
    const WyreboxDaemonFactMutationRequest *mutation, const gchar *fact_id,
    const gchar *source, guint64 journal_offset, guint64 journal_sequence,
    GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    g_autofree gchar *args_json = fact_arguments_to_json (mutation->arguments);
    const gchar *message_id = mutation->arguments != NULL &&
        mutation->arguments[0] != NULL ? mutation->arguments[0] : "";

    if (!materializer_prepare (self,
        "UPDATE message_facts SET created_at_unix_us = ?, "
        "retracted_at_unix_us = 0, journal_offset = ?, journal_sequence = ? "
        "WHERE fact_id = ? AND retracted_at_unix_us <> 0;", &statement,
        error) ||
        !bind_uint64 (statement, 1, journal_sequence, error) ||
        !bind_uint64 (statement, 2, journal_offset, error) ||
        !bind_uint64 (statement, 3, journal_sequence, error) ||
        !bind_varchar (statement, 4, fact_id, error) ||
        !materializer_execute_prepared (statement, error))
        return FALSE;

    duckdb_destroy_prepare (&statement);
    return materializer_prepare (self,
               "INSERT OR IGNORE INTO message_facts ("
               "fact_id, account_id, message_id, object_id, predicate, "
               "args_json, source, confidence_ppm, created_at_unix_us, "
               "retracted_at_unix_us, journal_offset, journal_sequence"
               ") SELECT ?, ?, ?, COALESCE(("
               "SELECT object_id FROM messages "
               "WHERE message_id = ? AND account_id = ?), ''), "
               "?, ?, ?, 1000000, ?, 0, ?, ?;", &statement, error)
           && bind_varchar (statement, 1, fact_id, error)
           && bind_varchar (statement, 2, mutation->scope_id, error)
           && bind_varchar (statement, 3, message_id, error)
           && bind_varchar (statement, 4, message_id, error)
           && bind_varchar (statement, 5, mutation->scope_id, error)
           && bind_varchar (statement, 6, mutation->predicate_id, error)
           && bind_varchar (statement, 7, args_json, error)
           && bind_varchar (statement, 8, source, error)
           && bind_uint64 (statement, 9, journal_sequence, error)
           && bind_uint64 (statement, 10, journal_offset, error)
           && bind_uint64 (statement, 11, journal_sequence, error)
           && materializer_execute_prepared (statement, error);
}

static gboolean
materializer_retract_fact (WyreboxDeliveryMaterializer *self,
    const gchar *fact_id, guint64 journal_offset, guint64 journal_sequence,
    GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;

    return materializer_prepare (self,
               "UPDATE message_facts SET retracted_at_unix_us = ?, "
               "journal_offset = ?, journal_sequence = ? "
               "WHERE fact_id = ? AND retracted_at_unix_us = 0;", &statement,
               error)
           && bind_uint64 (statement, 1, journal_sequence, error)
           && bind_uint64 (statement, 2, journal_offset, error)
           && bind_uint64 (statement, 3, journal_sequence, error)
           && bind_varchar (statement, 4, fact_id, error)
           && materializer_execute_prepared (statement, error);
}

gboolean
wyrebox_delivery_materializer_apply_fact_mutation (WyreboxDeliveryMaterializer
    *self, const WyreboxDaemonFactMutationRequest *mutation,
    guint64 journal_offset, guint64 journal_sequence,
    gboolean advance_checkpoint, GError **error)
{
    g_autofree gchar *source = NULL;
    g_autofree gchar *fact_id = NULL;
    gboolean applied = FALSE;

    g_return_val_if_fail (WYREBOX_IS_DELIVERY_MATERIALIZER (self), FALSE);
    g_return_val_if_fail (mutation != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    if (mutation->scope_id == NULL || mutation->scope_id[0] == '\0' ||
        mutation->predicate_id == NULL || mutation->predicate_id[0] == '\0' ||
        journal_sequence == 0) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "fact mutation at sequence %" G_GUINT64_FORMAT
            " needs a scope, a predicate, and a nonzero journal sequence",
            journal_sequence);
        return FALSE;
    }

    source = g_strdup_printf ("fact-mutation:%s", mutation->scope_id);
    fact_id = build_fact_id (source, mutation->predicate_id,
            mutation->arguments);

    if (!materializer_query (self, "BEGIN TRANSACTION;", error))
        return FALSE;

    switch (mutation->mutation) {
    case WYREBOX_DAEMON_FACT_MUTATION_INSERT:
        applied = materializer_insert_fact (self, mutation, fact_id, source,
                journal_offset, journal_sequence, error);
        break;
    case WYREBOX_DAEMON_FACT_MUTATION_RETRACT:
        applied = materializer_retract_fact (self, fact_id, journal_offset,
                journal_sequence, error);
        break;
    default:
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "unknown fact mutation kind %d", (int)mutation->mutation);
        break;
    }

    if (!applied ||
        (advance_checkpoint && !materializer_save_checkpoint (self,
        journal_offset, journal_sequence, error)) ||
        !materializer_query (self, "COMMIT;", error)) {
        materializer_rollback_quietly (self);
        return FALSE;
    }

    return TRUE;
}

static gboolean
materializer_insert_extracted_fact (WyreboxDeliveryMaterializer *self,
    const WyreboxFactsExtractedPayload *payload, const WyreboxFactRecord *fact,
    guint64 journal_offset, guint64 journal_sequence, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    g_autofree gchar *fact_id = NULL;
    g_autofree gchar *args_json = NULL;

    if (fact->predicate == NULL || fact->source == NULL || fact->args == NULL
        || g_strcmp0 (fact->args[0], payload->message_id) != 0) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "extracted fact at sequence %" G_GUINT64_FORMAT
            " does not describe message %s", journal_sequence,
            payload->message_id);
        return FALSE;
    }

    fact_id = build_fact_id (fact->source, fact->predicate, fact->args);
    args_json = fact_arguments_to_json (fact->args);

    return materializer_prepare (self,
               "INSERT OR IGNORE INTO message_facts ("
               "fact_id, account_id, message_id, object_id, predicate, "
               "args_json, source, confidence_ppm, created_at_unix_us, "
               "retracted_at_unix_us, journal_offset, journal_sequence"
               ") SELECT ?, ?, ?, COALESCE(("
               "SELECT object_id FROM messages "
               "WHERE message_id = ? AND account_id = ?), ''), "
               "?, ?, ?, ?, ?, 0, ?, ?;", &statement, error)
           && bind_varchar (statement, 1, fact_id, error)
           && bind_varchar (statement, 2, payload->account_id, error)
           && bind_varchar (statement, 3, payload->message_id, error)
           && bind_varchar (statement, 4, payload->message_id, error)
           && bind_varchar (statement, 5, payload->account_id, error)
           && bind_varchar (statement, 6, fact->predicate, error)
           && bind_varchar (statement, 7, args_json, error)
           && bind_varchar (statement, 8, fact->source, error)
           && bind_uint64 (statement, 9, fact->confidence_ppm, error)
           && bind_uint64 (statement, 10, journal_sequence, error)
           && bind_uint64 (statement, 11, journal_offset, error)
           && bind_uint64 (statement, 12, journal_sequence, error)
           && materializer_execute_prepared (statement, error);
}

static gboolean
materializer_insert_fact_extraction (WyreboxDeliveryMaterializer *self,
    const WyreboxFactsExtractedPayload *payload, guint64 journal_offset,
    guint64 journal_sequence, gboolean *out_inserted, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    guint64 existing = 0;

    if (!materializer_prepare (self,
        "SELECT count(*) FROM message_fact_extractions "
        "WHERE account_id = ? AND message_id = ?;", &statement, error) ||
        !bind_varchar (statement, 1, payload->account_id, error) ||
        !bind_varchar (statement, 2, payload->message_id, error) ||
        !materializer_count_prepared (statement, &existing, error))
        return FALSE;

    *out_inserted = existing == 0;
    if (existing != 0)
        return TRUE;

    duckdb_destroy_prepare (&statement);
    return materializer_prepare (self,
               "INSERT INTO message_fact_extractions ("
               "account_id, message_id, fact_count, journal_offset, "
               "journal_sequence) VALUES (?, ?, ?, ?, ?);", &statement, error)
           && bind_varchar (statement, 1, payload->account_id, error)
           && bind_varchar (statement, 2, payload->message_id, error)
           && bind_uint64 (statement, 3,
               payload->facts != NULL ? payload->facts->len : 0, error)
           && bind_uint64 (statement, 4, journal_offset, error)
           && bind_uint64 (statement, 5, journal_sequence, error)
           && materializer_execute_prepared (statement, error);
}

static gboolean
materializer_apply_facts_extracted_rows (WyreboxDeliveryMaterializer *self,
    const WyreboxFactsExtractedPayload *payload, guint64 journal_offset,
    guint64 journal_sequence, GError **error)
{
    gboolean inserted = FALSE;

    if (!materializer_insert_fact_extraction (self, payload, journal_offset,
        journal_sequence, &inserted, error))
        return FALSE;

    for (guint i = 0; inserted && payload->facts != NULL &&
        i < payload->facts->len; i++) {
        if (!materializer_insert_extracted_fact (self, payload,
            g_ptr_array_index (payload->facts, i), journal_offset,
            journal_sequence, error))
            return FALSE;
    }

    return TRUE;
}

gboolean
wyrebox_delivery_materializer_apply_facts_extracted (WyreboxDeliveryMaterializer
    *self, const WyreboxFactsExtractedPayload *payload,
    guint64 journal_offset, guint64 journal_sequence,
    gboolean advance_checkpoint, GError **error)
{
    g_return_val_if_fail (WYREBOX_IS_DELIVERY_MATERIALIZER (self), FALSE);
    g_return_val_if_fail (payload != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    if (payload->account_id == NULL || payload->account_id[0] == '\0' ||
        payload->message_id == NULL || payload->message_id[0] == '\0' ||
        journal_sequence == 0) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "facts extraction at sequence %" G_GUINT64_FORMAT
            " needs an account, a message, and a nonzero journal sequence",
            journal_sequence);
        return FALSE;
    }

    if (!materializer_query (self, "BEGIN TRANSACTION;", error))
        return FALSE;

    if (!materializer_apply_facts_extracted_rows (self, payload,
        journal_offset, journal_sequence, error) ||
        (advance_checkpoint && !materializer_save_checkpoint (self,
        journal_offset, journal_sequence, error)) ||
        !materializer_query (self, "COMMIT;", error)) {
        materializer_rollback_quietly (self);
        return FALSE;
    }

    return TRUE;
}

gboolean
wyrebox_delivery_materializer_apply_mailbox_identity_assigned (
    WyreboxDeliveryMaterializer *self,
    const WyreboxMailboxIdentityAssignedPayload *payload,
    guint64 journal_offset, guint64 journal_sequence,
    gboolean advance_checkpoint, GError **error)
{
    const gchar *namespace_kind = NULL;

    g_return_val_if_fail (WYREBOX_IS_DELIVERY_MATERIALIZER (self), FALSE);
    g_return_val_if_fail (payload != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    namespace_kind = wyrebox_mailbox_identity_namespace_kind_to_string
            (payload->namespace_kind);
    if (payload->account_id == NULL || payload->account_id[0] == '\0' ||
        payload->namespace_id == NULL || payload->namespace_id[0] == '\0' ||
        namespace_kind == NULL ||
        !wyrebox_mailbox_guid_text_is_valid (payload->mailbox_guid) ||
        journal_sequence == 0) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "mailbox identity at sequence %" G_GUINT64_FORMAT
            " needs an account, a known namespace, a namespace id, a "
            "lowercase UUIDv7 GUID, and a nonzero journal sequence",
            journal_sequence);
        return FALSE;
    }

    if (!materializer_query (self, "BEGIN TRANSACTION;", error))
        return FALSE;

    if (!wyrebox_mailbox_identity_row_insert (self->connection, payload,
        journal_offset, journal_sequence, error) ||
        (advance_checkpoint && !materializer_save_checkpoint (self,
        journal_offset, journal_sequence, error)) ||
        !materializer_query (self, "COMMIT;", error)) {
        materializer_rollback_quietly (self);
        return FALSE;
    }

    return TRUE;
}

static gboolean
materializer_upsert_view_membership (WyreboxDeliveryMaterializer *self,
    const WyreboxDerivedViewMembershipChangedPayload *payload, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    guint64 existing = 0;
    guint64 conflicting = 0;

    if (!materializer_prepare (self,
        "SELECT count(*), count(*) FILTER (WHERE account_id <> ? "
        "OR view_id <> ? OR message_id <> ? OR uid <> ? "
        "OR rule_version_hash <> ?) "
        "FROM derived_view_memberships WHERE membership_id = ?;",
        &statement, error) ||
        !bind_varchar (statement, 1, payload->account_id, error) ||
        !bind_varchar (statement, 2, payload->view_id, error) ||
        !bind_varchar (statement, 3, payload->message_id, error) ||
        !bind_uint64 (statement, 4, payload->uid, error) ||
        !bind_varchar (statement, 5, payload->rule_version_hash, error) ||
        !bind_varchar (statement, 6, payload->membership_id, error))
        return FALSE;

    {
        g_auto (duckdb_result) result = { 0 };

        if (duckdb_execute_prepared (statement, &result) != DuckDBSuccess ||
            duckdb_row_count (&result) != 1) {
            g_set_error (error,
                G_IO_ERROR,
                G_IO_ERROR_FAILED,
                "DuckDB delivery materializer membership lookup failed: %s",
                duckdb_result_error (&result) != NULL ?
                duckdb_result_error (&result) : "unexpected result");
            return FALSE;
        }
        existing = duckdb_value_uint64 (&result, 0, 0);
        conflicting = duckdb_value_uint64 (&result, 1, 0);
    }
    duckdb_destroy_prepare (&statement);

    if (conflicting != 0) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "derived view membership %s changed identity or UID %"
            G_GUINT64_FORMAT, payload->membership_id, payload->uid);
        return FALSE;
    }

    if (existing != 0)
        return materializer_prepare (self,
                   "UPDATE derived_view_memberships SET is_visible = ?, "
                   "materialized_at_unix_us = ? WHERE membership_id = ?;",
                   &statement, error)
               && bind_boolean (statement, 1, payload->is_visible, error)
               && bind_uint64 (statement, 2,
                   payload->materialized_at_unix_us, error)
               && bind_varchar (statement, 3, payload->membership_id, error)
               && materializer_execute_prepared (statement, error);

    return materializer_prepare (self,
               "INSERT INTO derived_view_memberships ("
               "membership_id, account_id, view_id, message_id, uid, "
               "is_visible, rule_version_hash, materialized_at_unix_us"
               ") VALUES (?, ?, ?, ?, ?, ?, ?, ?);", &statement, error)
           && bind_varchar (statement, 1, payload->membership_id, error)
           && bind_varchar (statement, 2, payload->account_id, error)
           && bind_varchar (statement, 3, payload->view_id, error)
           && bind_varchar (statement, 4, payload->message_id, error)
           && bind_uint64 (statement, 5, payload->uid, error)
           && bind_boolean (statement, 6, payload->is_visible, error)
           && bind_varchar (statement, 7, payload->rule_version_hash, error)
           && bind_uint64 (statement, 8, payload->materialized_at_unix_us,
               error)
           && materializer_execute_prepared (statement, error);
}

static gboolean
materializer_advance_view_uid_state (WyreboxDeliveryMaterializer *self,
    const WyreboxDerivedViewMembershipChangedPayload *payload, GError **error)
{
    g_auto (duckdb_prepared_statement) statement = NULL;
    guint64 mismatched = 0;

    if (!materializer_prepare (self,
        "INSERT OR IGNORE INTO mailbox_uid_state ("
        "account_id, namespace_kind, namespace_id, uidnext, uidvalidity"
        ") VALUES (?, 'derived_view', ?, ?, ?);", &statement, error) ||
        !bind_varchar (statement, 1, payload->account_id, error) ||
        !bind_varchar (statement, 2, payload->view_id, error) ||
        !bind_uint64 (statement, 3, payload->uid + 1, error) ||
        !bind_uint64 (statement, 4, payload->uidvalidity, error) ||
        !materializer_execute_prepared (statement, error))
        return FALSE;

    duckdb_destroy_prepare (&statement);
    if (!materializer_prepare (self,
        "SELECT count(*) FROM mailbox_uid_state WHERE account_id = ? "
        "AND namespace_kind = 'derived_view' AND namespace_id = ? "
        "AND uidvalidity <> ?;", &statement, error) ||
        !bind_varchar (statement, 1, payload->account_id, error) ||
        !bind_varchar (statement, 2, payload->view_id, error) ||
        !bind_uint64 (statement, 3, payload->uidvalidity, error) ||
        !materializer_count_prepared (statement, &mismatched, error))
        return FALSE;

    if (mismatched != 0) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "derived view %s has a different UIDVALIDITY than %"
            G_GUINT64_FORMAT, payload->view_id, payload->uidvalidity);
        return FALSE;
    }

    duckdb_destroy_prepare (&statement);
    return materializer_prepare (self,
               "UPDATE mailbox_uid_state SET uidnext = ? WHERE account_id = ? "
               "AND namespace_kind = 'derived_view' AND namespace_id = ? "
               "AND uidnext < ?;", &statement, error)
           && bind_uint64 (statement, 1, payload->uid + 1, error)
           && bind_varchar (statement, 2, payload->account_id, error)
           && bind_varchar (statement, 3, payload->view_id, error)
           && bind_uint64 (statement, 4, payload->uid + 1, error)
           && materializer_execute_prepared (statement, error);
}

gboolean
wyrebox_delivery_materializer_apply_membership_change (
    WyreboxDeliveryMaterializer *self,
    const WyreboxDerivedViewMembershipChangedPayload *payload,
    guint64 journal_offset, guint64 journal_sequence,
    gboolean advance_checkpoint, GError **error)
{
    g_return_val_if_fail (WYREBOX_IS_DELIVERY_MATERIALIZER (self), FALSE);
    g_return_val_if_fail (payload != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    if (payload->account_id == NULL || payload->view_id == NULL ||
        payload->message_id == NULL || payload->membership_id == NULL ||
        payload->rule_version_hash == NULL || payload->uid == 0 ||
        payload->uid == G_MAXUINT64 || payload->uidvalidity == 0) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "derived view membership change at sequence %" G_GUINT64_FORMAT
            " is incomplete", journal_sequence);
        return FALSE;
    }

    if (!materializer_query (self, "BEGIN TRANSACTION;", error))
        return FALSE;

    if (!materializer_insert_account (self, payload->account_id, error) ||
        !materializer_upsert_view_membership (self, payload, error) ||
        !materializer_advance_view_uid_state (self, payload, error) ||
        (advance_checkpoint && !materializer_save_checkpoint (self,
        journal_offset, journal_sequence, error)) ||
        !materializer_query (self, "COMMIT;", error)) {
        materializer_rollback_quietly (self);
        return FALSE;
    }

    return TRUE;
}
