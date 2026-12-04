#pragma once

#include "wyrebox-daemon-delivery-materialization.h"
#include "wyrebox-daemon-message-append-service.h"
#include "wyrebox-journal-writer.h"
#include "wyrebox-local-object-store.h"
#include "wyrebox-mailbox-identity-minter.h"

#include <glib-object.h>

/* *INDENT-OFF* */
G_BEGIN_DECLS

/*
 * Creates a message append service backed by the mutation journal.
 *
 * Under the daemon mutation route lock, each call runs a catch-up pass, then
 * validates the destination mailbox, makes sure it has a mailbox identity, and
 * reserves a UID in DuckDB under a service connection lock, durably stores the
 * raw object under the journal append guard, appends one MessageAppended
 * record, and schedules another catch-up pass.
 *
 * A destination without an identity, such as an account's never-materialized
 * INBOX, gets one from @identity_minter before its UID is reserved (ADR 0008),
 * so a failed identity append is a temporary failure that consumes no UID.
 * The fallback INBOX id "inbox:<account>" is accepted only while delivery
 * materialization resolves the account's INBOX to it; that resolution takes
 * the materialization lock before the connection lock. The connection lock
 * is held while minting, which the minter's lock order permits:
 * materialization lock, connection lock, mint lock, journal append lock.
 *
 * @identity_minter: (transfer none): a reference is kept.
 */
WyreboxDaemonMessageAppendService *
wyrebox_daemon_message_append_service_new_journaled (
    const char *catalog_path,
    WyreboxJournalWriter *journal_writer,
    WyreboxLocalObjectStore *object_store,
    WyreboxDaemonDeliveryMaterialization *materialization,
    WyreboxMailboxIdentityMinter *identity_minter,
    GError **error);

G_END_DECLS
/* *INDENT-ON* */
