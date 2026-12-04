#include "wyrebox-daemon-mailbox-identity-adoption.h"

#include "wyrebox-delivery-materializer.h"

#include <gio/gio.h>

gboolean
wyrebox_daemon_mailbox_identity_mint_delivery_inbox (
    WyreboxMailboxIdentityMinter *minter,
    WyreboxDaemonDeliveryMaterialization *materialization,
    const gchar *account_id, GError **error)
{
    g_autofree gchar *fallback_id = NULL;
    g_autofree gchar *mailbox_id = NULL;
    g_autoptr (GError) local_error = NULL;

    g_return_val_if_fail (WYREBOX_IS_MAILBOX_IDENTITY_MINTER (minter), FALSE);
    g_return_val_if_fail (WYREBOX_IS_DAEMON_DELIVERY_MATERIALIZATION (
            materialization), FALSE);
    g_return_val_if_fail (account_id != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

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
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_BUSY,
            "INBOX of %s cannot be resolved for its mailbox identity "
            "(%s %d): %s", account_id,
            g_quark_to_string (local_error->domain), local_error->code,
            local_error->message);
        return FALSE;
    }

    return wyrebox_mailbox_identity_minter_ensure (minter, account_id,
               WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, mailbox_id, NULL,
               NULL, error);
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
