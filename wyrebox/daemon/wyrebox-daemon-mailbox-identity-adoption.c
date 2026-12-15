#include "wyrebox-daemon-mailbox-identity-adoption.h"

#include "wyrebox-delivery-materializer.h"
#include "wyrebox-journal-reader.h"
#include "wyrebox-message-appended-payload.h"
#include "wyrebox-message-delivered-payload.h"

#include <gio/gio.h>
#include <string.h>

/*
 * A failed INBOX resolution is G_IO_ERROR_BUSY, so a delivery is retried,
 * except that with @out_unresolved an inconsistent catalog stays
 * G_IO_ERROR_INVALID_DATA and sets *@out_unresolved, which startup adoption
 * skips with a warning.
 */
static gboolean
mint_inbox (WyreboxMailboxIdentityMinter *minter,
    WyreboxDaemonDeliveryMaterialization *materialization,
    const gchar *account_id, gboolean *out_unresolved,
    gboolean *out_appended, GError **error)
{
    g_autofree gchar *fallback_id = NULL;
    g_autofree gchar *mailbox_id = NULL;
    g_autoptr (GError) local_error = NULL;

    /*
     * Delivery materialization only ever creates "inbox:<account>" rows, so
     * after the first delivery of an account this avoids the catalog. An
     * INBOX seeded with another id is resolved on every delivery.
     */
    fallback_id = wyrebox_delivery_materializer_inbox_fallback_id (account_id);
    if (wyrebox_mailbox_identity_minter_lookup (minter, account_id,
        WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, fallback_id, NULL))
        return TRUE;

    if (!wyrebox_daemon_delivery_materialization_resolve_inbox_id (
            materialization, account_id, &mailbox_id, &local_error)) {
        gboolean invalid_data = out_unresolved != NULL &&
            g_error_matches (local_error, G_IO_ERROR,
                G_IO_ERROR_INVALID_DATA);

        if (invalid_data)
            *out_unresolved = TRUE;

        g_set_error (error,
            G_IO_ERROR,
            invalid_data ? G_IO_ERROR_INVALID_DATA : G_IO_ERROR_BUSY,
            "INBOX of %s cannot be resolved for its mailbox identity "
            "(%s %d): %s", account_id,
            g_quark_to_string (local_error->domain), local_error->code,
            local_error->message);
        return FALSE;
    }

    return wyrebox_mailbox_identity_minter_ensure (minter, account_id,
               WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, mailbox_id,
               out_appended, NULL, error);
}

gboolean
wyrebox_daemon_mailbox_identity_mint_delivery_inbox (
    WyreboxMailboxIdentityMinter *minter,
    WyreboxDaemonDeliveryMaterialization *materialization,
    const gchar *account_id, GError **error)
{
    g_return_val_if_fail (WYREBOX_IS_MAILBOX_IDENTITY_MINTER (minter), FALSE);
    g_return_val_if_fail (WYREBOX_IS_DAEMON_DELIVERY_MATERIALIZATION (
            materialization), FALSE);
    g_return_val_if_fail (account_id != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    return mint_inbox (minter, materialization, account_id, NULL, NULL,
               error);
}

gboolean
wyrebox_daemon_mailbox_identity_mint_derived_view (const gchar *account_id,
    const gchar *view_id, gpointer user_data, gchar **out_guid,
    guint64 *out_journal_offset, guint64 *out_journal_sequence,
    GError **error)
{
    WyreboxMailboxIdentityMinter *minter = user_data;
    gboolean appended = FALSE;

    g_return_val_if_fail (WYREBOX_IS_MAILBOX_IDENTITY_MINTER (minter), FALSE);
    g_return_val_if_fail (out_guid != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    if (!wyrebox_mailbox_identity_minter_ensure_record (minter, account_id,
        WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW, view_id, &appended,
        out_guid, out_journal_offset, out_journal_sequence, error))
        return FALSE;

    if (appended) {
        g_message ("minted mailbox identity %s for derived view %s of %s",
            *out_guid, view_id, account_id);
    }
    return TRUE;
}

typedef struct
{
    WyreboxMailboxIdentityMinter *minter;
    WyreboxDaemonDeliveryMaterialization *materialization;
    /* Accounts whose INBOX was already adopted. */
    GHashTable *inbox_accounts;
    guint adopted;
} Adoption;

/*
 * The minter refuses empty or non-UTF-8 keys as invalid arguments; at startup
 * they are journal or catalog data that can never be adopted, so startup
 * fails with EX_DATAERR rather than being retried. Both ids are non-NULL:
 * catalog columns and decoded APPEND fields are required, and deliveries
 * without an account are skipped earlier.
 */
static gboolean
check_adoptable (const gchar *what, const gchar *account_id,
    const gchar *id, GError **error)
{
    g_autofree gchar *id_text = NULL;
    g_autofree gchar *account_text = NULL;

    if (account_id[0] != '\0' && id[0] != '\0' &&
        g_utf8_validate (account_id, -1, NULL) &&
        g_utf8_validate (id, -1, NULL))
        return TRUE;

    id_text = g_strescape (id, NULL);
    account_text = g_strescape (account_id, NULL);
    g_set_error (error,
        G_IO_ERROR,
        G_IO_ERROR_INVALID_DATA,
        "%s \"%s\" of account \"%s\" cannot be given a mailbox identity",
        what, id_text, account_text);
    return FALSE;
}

static gboolean
adopt_mailbox (Adoption *adoption, const gchar *account_id,
    const gchar *mailbox_id, GError **error)
{
    g_autofree gchar *fallback_id =
        wyrebox_delivery_materializer_inbox_fallback_id (account_id);
    gboolean appended = FALSE;

    if (!check_adoptable ("mailbox", account_id, mailbox_id, error))
        return FALSE;

    if (g_strcmp0 (mailbox_id, fallback_id) == 0) {
        g_autoptr (GError) inbox_error = NULL;
        gboolean unresolved = FALSE;

        if (g_hash_table_contains (adoption->inbox_accounts, account_id))
            return TRUE;
        g_hash_table_add (adoption->inbox_accounts, g_strdup (account_id));
        if (!mint_inbox (adoption->minter, adoption->materialization,
            account_id, &unresolved, &appended, &inbox_error)) {
            /*
             * Delivery materialization holds an account whose INBOX the
             * catalog cannot resolve (ADR 0003), so startup goes on; the
             * identity is minted once the catalog is fixed.
             */
            if (!unresolved) {
                g_propagate_error (error, g_steal_pointer (&inbox_error));
                return FALSE;
            }
            g_warning ("mailbox identity adoption skipped the INBOX of "
                "account %s: %s", account_id, inbox_error->message);
            return TRUE;
        }
    } else if (!wyrebox_mailbox_identity_minter_ensure (adoption->minter,
        account_id, WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, mailbox_id,
        &appended, NULL, error)) {
        return FALSE;
    }

    if (appended)
        adoption->adopted++;
    return TRUE;
}

static gboolean
adopt_derived_view (Adoption *adoption, const gchar *account_id,
    const gchar *view_id, GError **error)
{
    gboolean appended = FALSE;

    if (!check_adoptable ("derived view", account_id, view_id, error) ||
        !wyrebox_mailbox_identity_minter_ensure (adoption->minter, account_id,
        WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW, view_id, &appended,
        NULL, error))
        return FALSE;

    if (appended)
        adoption->adopted++;
    return TRUE;
}

static gboolean
adopt_journal_record (Adoption *adoption, const WyreboxJournalRecord *record,
    GError **error)
{
    if (record->event_type == WYREBOX_JOURNAL_EVENT_MESSAGE_DELIVERED) {
        g_auto (WyreboxMessageDeliveredPayload) payload = { 0 };
        g_autofree gchar *fallback_id = NULL;

        if (!wyrebox_message_delivered_payload_decode (record->payload,
            &payload, error))
            return FALSE;
        if (payload.account_identity == NULL)
            return TRUE;
        fallback_id = wyrebox_delivery_materializer_inbox_fallback_id (
            payload.account_identity);
        return adopt_mailbox (adoption, payload.account_identity, fallback_id,
                   error);
    }

    if (record->event_type == WYREBOX_JOURNAL_EVENT_MESSAGE_APPENDED) {
        g_auto (WyreboxMessageAppendedPayload) payload = { 0 };

        if (!wyrebox_message_appended_payload_decode (record->payload,
            &payload, error))
            return FALSE;
        return adopt_mailbox (adoption, payload.account_id,
                   payload.mailbox_id, error);
    }

    return TRUE;
}

struct _WyreboxDaemonMailboxIdentityAdoptionScan
{
    /*
     * WyreboxDeliveryMaterializerMailboxKey, in the order the keys first
     * appear in the journal.
     */
    GPtrArray *keys;
    /* Length-prefixed "account mailbox" of every key in @keys. */
    GHashTable *seen;
    /* The first payload that did not decode; nothing is collected after. */
    GError *error;
    gboolean has_last;
    guint64 last_offset;
    guint64 last_sequence;
};

WyreboxDaemonMailboxIdentityAdoptionScan *
wyrebox_daemon_mailbox_identity_adoption_scan_new (void)
{
    WyreboxDaemonMailboxIdentityAdoptionScan *scan =
        g_new0 (WyreboxDaemonMailboxIdentityAdoptionScan, 1);

    scan->keys = g_ptr_array_new_with_free_func (
        (GDestroyNotify)wyrebox_delivery_materializer_mailbox_key_free);
    scan->seen = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
            NULL);
    return scan;
}

void
wyrebox_daemon_mailbox_identity_adoption_scan_free (
    WyreboxDaemonMailboxIdentityAdoptionScan *scan)
{
    if (scan == NULL)
        return;

    g_ptr_array_unref (scan->keys);
    g_hash_table_unref (scan->seen);
    g_clear_error (&scan->error);
    g_free (scan);
}

static void
scan_add_key (WyreboxDaemonMailboxIdentityAdoptionScan *scan,
    const gchar *account_id, const gchar *mailbox_id)
{
    WyreboxDeliveryMaterializerMailboxKey *key = NULL;
    gchar *seen_key = g_strdup_printf ("%" G_GSIZE_FORMAT ":%s%s",
            strlen (account_id), account_id, mailbox_id);

    if (!g_hash_table_add (scan->seen, seen_key))
        return;

    key = g_new0 (WyreboxDeliveryMaterializerMailboxKey, 1);
    key->account_id = g_strdup (account_id);
    key->mailbox_id = g_strdup (mailbox_id);
    g_ptr_array_add (scan->keys, key);
}

void
wyrebox_daemon_mailbox_identity_adoption_scan_observe (
    const WyreboxJournalRecord *record, gpointer user_data)
{
    WyreboxDaemonMailboxIdentityAdoptionScan *scan = user_data;

    g_return_if_fail (record != NULL);
    g_return_if_fail (scan != NULL);

    scan->has_last = TRUE;
    scan->last_offset = record->offset;
    scan->last_sequence = record->sequence;
    if (scan->error != NULL)
        return;

    if (record->event_type == WYREBOX_JOURNAL_EVENT_MESSAGE_DELIVERED) {
        g_auto (WyreboxMessageDeliveredPayload) payload = { 0 };
        g_autofree gchar *fallback_id = NULL;

        if (!wyrebox_message_delivered_payload_decode (record->payload,
            &payload, &scan->error))
            return;
        if (payload.account_identity == NULL)
            return;
        fallback_id = wyrebox_delivery_materializer_inbox_fallback_id (
            payload.account_identity);
        scan_add_key (scan, payload.account_identity, fallback_id);
    } else if (record->event_type == WYREBOX_JOURNAL_EVENT_MESSAGE_APPENDED) {
        g_auto (WyreboxMessageAppendedPayload) payload = { 0 };

        if (!wyrebox_message_appended_payload_decode (record->payload,
            &payload, &scan->error))
            return;
        scan_add_key (scan, payload.account_id, payload.mailbox_id);
    }
}

/*
 * Adopts the keys @scan collected in journal order, then fails with the
 * decode error that ended the collection, if any, as reading the journal
 * would have.
 */
static gboolean
adopt_scanned_keys (Adoption *adoption,
    WyreboxDaemonMailboxIdentityAdoptionScan *scan, GError **error)
{
    for (guint i = 0; i < scan->keys->len; i++) {
        const WyreboxDeliveryMaterializerMailboxKey *key =
            g_ptr_array_index (scan->keys, i);

        if (!adopt_mailbox (adoption, key->account_id, key->mailbox_id,
            error))
            return FALSE;
    }

    if (scan->error != NULL) {
        g_propagate_error (error, g_error_copy (scan->error));
        return FALSE;
    }
    return TRUE;
}

static gboolean
check_scan_matches (WyreboxMailboxIdentityMinter *minter,
    WyreboxDaemonMailboxIdentityAdoptionScan *scan, GError **error)
{
    guint64 rebuild_end =
        wyrebox_mailbox_identity_minter_get_rebuild_end (minter);

    if (scan->has_last ? scan->last_offset < rebuild_end : rebuild_end == 0)
        return TRUE;

    g_set_error (error,
        G_IO_ERROR,
        G_IO_ERROR_INVALID_ARGUMENT,
        "mailbox identity adoption scan did not observe the minter's "
        "registry rebuild up to journal offset %" G_GUINT64_FORMAT,
        rebuild_end);
    return FALSE;
}

static gboolean
adopt (WyreboxMailboxIdentityMinter *minter,
    WyreboxDaemonDeliveryMaterialization *materialization,
    WyreboxJournalWriter *writer, const gchar *journal_root_dir,
    WyreboxDaemonMailboxIdentityAdoptionScan *scan, guint *out_adopted,
    GError **error)
{
    g_autoptr (GHashTable) inbox_accounts =
        g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
    Adoption adoption = { minter, materialization, inbox_accounts, 0 };
    g_autoptr (GPtrArray) mailboxes = NULL;
    g_autoptr (GPtrArray) views = NULL;
    g_autoptr (WyreboxJournalReader) reader = NULL;
    guint64 durable_end = 0;
    guint64 start = 0;

    if (scan != NULL && !check_scan_matches (minter, scan, error))
        return FALSE;

    /* Records adoption appends itself carry no keys, so stop before them. */
    durable_end = wyrebox_journal_writer_get_durable_end (writer);

    if (!wyrebox_daemon_delivery_materialization_list_mailboxes (
            materialization, &mailboxes, error))
        return FALSE;
    for (guint i = 0; i < mailboxes->len; i++) {
        const WyreboxDeliveryMaterializerMailboxKey *key =
            g_ptr_array_index (mailboxes, i);

        if (!adopt_mailbox (&adoption, key->account_id, key->mailbox_id,
            error))
            return FALSE;
    }

    if (!wyrebox_daemon_delivery_materialization_list_derived_views (
            materialization, &views, error))
        return FALSE;
    for (guint i = 0; i < views->len; i++) {
        const WyreboxDeliveryMaterializerMailboxKey *key =
            g_ptr_array_index (views, i);

        if (!adopt_derived_view (&adoption, key->account_id, key->mailbox_id,
            error))
            return FALSE;
    }

    if (scan != NULL) {
        if (!adopt_scanned_keys (&adoption, scan, error))
            return FALSE;
        start = wyrebox_mailbox_identity_minter_get_rebuild_end (minter);
    }

    /*
     * With a scan, only records appended after the rebuild are left: after
     * a restart of an adopted journal there are usually none.
     */
    if (durable_end > start) {
        reader = wyrebox_journal_reader_new_with_limit (journal_root_dir,
                durable_end, error);
        if (reader == NULL)
            return FALSE;
        if (scan != NULL && scan->has_last &&
            !wyrebox_journal_reader_seek_after_checkpoint (reader,
            scan->last_offset, scan->last_sequence, error))
            return FALSE;
    }
    for (; reader != NULL;) {
        g_auto (WyreboxJournalRecord) record = { 0 };
        gboolean eof = FALSE;

        if (!wyrebox_journal_reader_read_next (reader, &record, &eof, error)) {
            if (!eof)
                return FALSE;
            break;
        }
        if (!adopt_journal_record (&adoption, &record, error))
            return FALSE;
    }

    if (out_adopted != NULL)
        *out_adopted = adoption.adopted;
    return TRUE;
}

gboolean
wyrebox_daemon_mailbox_identity_adopt (WyreboxMailboxIdentityMinter *minter,
    WyreboxDaemonDeliveryMaterialization *materialization,
    WyreboxJournalWriter *writer, const gchar *journal_root_dir,
    guint *out_adopted, GError **error)
{
    g_return_val_if_fail (WYREBOX_IS_MAILBOX_IDENTITY_MINTER (minter), FALSE);
    g_return_val_if_fail (WYREBOX_IS_DAEMON_DELIVERY_MATERIALIZATION (
            materialization), FALSE);
    g_return_val_if_fail (WYREBOX_IS_JOURNAL_WRITER (writer), FALSE);
    g_return_val_if_fail (journal_root_dir != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    return adopt (minter, materialization, writer, journal_root_dir, NULL,
               out_adopted, error);
}

gboolean
wyrebox_daemon_mailbox_identity_adopt_scanned (
    WyreboxMailboxIdentityMinter *minter,
    WyreboxDaemonDeliveryMaterialization *materialization,
    WyreboxJournalWriter *writer, const gchar *journal_root_dir,
    WyreboxDaemonMailboxIdentityAdoptionScan *scan, guint *out_adopted,
    GError **error)
{
    g_return_val_if_fail (WYREBOX_IS_MAILBOX_IDENTITY_MINTER (minter), FALSE);
    g_return_val_if_fail (WYREBOX_IS_DAEMON_DELIVERY_MATERIALIZATION (
            materialization), FALSE);
    g_return_val_if_fail (WYREBOX_IS_JOURNAL_WRITER (writer), FALSE);
    g_return_val_if_fail (journal_root_dir != NULL, FALSE);
    g_return_val_if_fail (scan != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    return adopt (minter, materialization, writer, journal_root_dir, scan,
               out_adopted, error);
}

typedef struct
{
    WyreboxMailboxIdentityMinter *minter;
    WyreboxDaemonDeliveryMaterialization *materialization;
} DeliveryMinting;

static void
delivery_minting_free (gpointer data)
{
    DeliveryMinting *minting = data;

    g_clear_object (&minting->minter);
    g_clear_object (&minting->materialization);
    g_free (minting);
}

static gboolean
mint_before_delivery (const char *account_identity, gpointer user_data,
    GError **error)
{
    DeliveryMinting *minting = user_data;

    return wyrebox_daemon_mailbox_identity_mint_delivery_inbox (
        minting->minter, minting->materialization, account_identity, error);
}

void
wyrebox_daemon_mailbox_identity_install_delivery_minting (
    WyreboxEmlIngestor *ingestor, WyreboxMailboxIdentityMinter *minter,
    WyreboxDaemonDeliveryMaterialization *materialization)
{
    DeliveryMinting *minting = NULL;

    g_return_if_fail (WYREBOX_IS_EML_INGESTOR (ingestor));
    g_return_if_fail (WYREBOX_IS_MAILBOX_IDENTITY_MINTER (minter));
    g_return_if_fail (WYREBOX_IS_DAEMON_DELIVERY_MATERIALIZATION (
            materialization));

    minting = g_new0 (DeliveryMinting, 1);
    minting->minter = g_object_ref (minter);
    minting->materialization = g_object_ref (materialization);
    wyrebox_eml_ingestor_set_pre_append_func (ingestor, mint_before_delivery,
        minting, delivery_minting_free);
}
