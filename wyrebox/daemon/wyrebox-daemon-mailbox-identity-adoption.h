#pragma once

#include "wyrebox-daemon-delivery-materialization.h"
#include "wyrebox-eml-ingestor.h"
#include "wyrebox-mailbox-identity-minter.h"

#include <glib-object.h>

/* *INDENT-OFF* */
G_BEGIN_DECLS

/*
 * Makes sure @account_id's INBOX has a mailbox identity before a delivery to
 * it is appended (ADR 0008). The namespace id is the INBOX mailbox id that
 * delivery materialization uses: when @minter already holds an identity for
 * "inbox:<account>", nothing else is read; otherwise the id is resolved with
 * wyrebox_daemon_delivery_materialization_resolve_inbox_id(), which takes and
 * releases the materialization lock before the mint lock is taken.
 *
 * Fails with G_IO_ERROR_BUSY when the INBOX cannot be resolved or the
 * identity cannot be appended, so the delivery is retried later, and with
 * the errors of wyrebox_mailbox_identity_minter_ensure() otherwise.
 *
 * Must not be called while holding the journal writer's append lock or the
 * mint lock.
 */
gboolean wyrebox_daemon_mailbox_identity_mint_delivery_inbox (
    WyreboxMailboxIdentityMinter *minter,
    WyreboxDaemonDeliveryMaterialization *materialization,
    const gchar *account_id,
    GError **error);

/*
 * Installs wyrebox_daemon_mailbox_identity_mint_delivery_inbox() as
 * @ingestor's pre-append function, so every delivery with an account mints
 * its INBOX identity first.
 *
 * @ingestor: (transfer none): the delivery ingestor.
 * @minter: (transfer none): a reference is kept by @ingestor.
 * @materialization: (transfer none): a reference is kept by @ingestor.
 */
void wyrebox_daemon_mailbox_identity_install_delivery_minting (
    WyreboxEmlIngestor *ingestor,
    WyreboxMailboxIdentityMinter *minter,
    WyreboxDaemonDeliveryMaterialization *materialization);

G_END_DECLS
/* *INDENT-ON* */
