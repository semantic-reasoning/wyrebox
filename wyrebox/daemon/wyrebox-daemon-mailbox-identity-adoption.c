#include "wyrebox-daemon-mailbox-identity-adoption.h"

#include "wyrebox-delivery-materializer.h"
#include "wyrebox-journal-reader.h"
#include "wyrebox-message-appended-payload.h"
#include "wyrebox-message-delivered-payload.h"

#include <gio/gio.h>

/*
 * A failed INBOX resolution is G_IO_ERROR_BUSY, so a delivery is retried,
 * except that with @keep_invalid_data an inconsistent catalog stays
 * G_IO_ERROR_INVALID_DATA, which fails startup instead of restarting it.
 */
static gboolean
mint_inbox (WyreboxMailboxIdentityMinter *minter,
    WyreboxDaemonDeliveryMaterialization *materialization,
    const gchar *account_id, gboolean keep_invalid_data,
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
        gboolean invalid_data = keep_invalid_data &&
            g_error_matches (local_error, G_IO_ERROR,
                G_IO_ERROR_INVALID_DATA);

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

    return mint_inbox (minter, materialization, account_id, FALSE, NULL,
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
        if (g_hash_table_contains (adoption->inbox_accounts, account_id))
            return TRUE;
        if (!mint_inbox (adoption->minter, adoption->materialization,
            account_id, TRUE, &appended, error))
            return FALSE;
        g_hash_table_add (adoption->inbox_accounts, g_strdup (account_id));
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

gboolean
wyrebox_daemon_mailbox_identity_adopt (WyreboxMailboxIdentityMinter *minter,
    WyreboxDaemonDeliveryMaterialization *materialization,
    WyreboxJournalWriter *writer, const gchar *journal_root_dir,
    guint *out_adopted, GError **error)
{
    g_autoptr (GHashTable) inbox_accounts =
        g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
    Adoption adoption = { minter, materialization, inbox_accounts, 0 };
    g_autoptr (GPtrArray) mailboxes = NULL;
    g_autoptr (GPtrArray) views = NULL;
    g_autoptr (WyreboxJournalReader) reader = NULL;
    guint64 durable_end = 0;

    g_return_val_if_fail (WYREBOX_IS_MAILBOX_IDENTITY_MINTER (minter), FALSE);
    g_return_val_if_fail (WYREBOX_IS_DAEMON_DELIVERY_MATERIALIZATION (
            materialization), FALSE);
    g_return_val_if_fail (WYREBOX_IS_JOURNAL_WRITER (writer), FALSE);
    g_return_val_if_fail (journal_root_dir != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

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

    reader = wyrebox_journal_reader_new_with_limit (journal_root_dir,
            durable_end, error);
    if (reader == NULL)
        return FALSE;
    for (;;) {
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
