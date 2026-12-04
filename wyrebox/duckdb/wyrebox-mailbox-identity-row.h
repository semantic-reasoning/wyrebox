#pragma once

#include "wyrebox-mailbox-identity-assigned-payload.h"

#include <duckdb.h>
#include <gio/gio.h>
#include <glib.h>

G_BEGIN_DECLS

/*
 * Inserts the mailbox_identities row of a MailboxIdentityAssigned record
 * (ADR 0008) through @connection, first-wins like catch-up replay: when the
 * payload's key already has a row, nothing is written and TRUE is returned.
 * The caller owns the surrounding transaction and validates @payload.
 *
 * @connection: an open connection to a catalog with schema version 13 or later.
 * @payload: (transfer none): the identity to insert.
 * @journal_offset: start offset of the identity record in the journal.
 * @journal_sequence: sequence of the identity record.
 *
 * Fails with G_IO_ERROR_INVALID_DATA when the namespace kind is unknown, when
 * the key is new but its GUID is already bound to another key, or when the
 * insert violates a catalog constraint, and with G_IO_ERROR_FAILED for other
 * DuckDB errors.
 */
gboolean wyrebox_mailbox_identity_row_insert (duckdb_connection connection,
    const WyreboxMailboxIdentityAssignedPayload *payload,
    guint64 journal_offset,
    guint64 journal_sequence,
    GError **error);

G_END_DECLS
