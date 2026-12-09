#pragma once

#include "wyrebox-journal-reader.h"
#include "wyrebox-journal-writer.h"
#include "wyrebox-mailbox-identity-assigned-payload.h"

#include <glib-object.h>

/* *INDENT-OFF* */
G_BEGIN_DECLS

#define WYREBOX_TYPE_MAILBOX_IDENTITY_MINTER \
  (wyrebox_mailbox_identity_minter_get_type())

G_DECLARE_FINAL_TYPE (WyreboxMailboxIdentityMinter,
    wyrebox_mailbox_identity_minter,
    WYREBOX,
    MAILBOX_IDENTITY_MINTER,
    GObject)

/*
 * Generates a new mailbox GUID: lowercase UUIDv7 text, as accepted by
 * wyrebox_mailbox_guid_text_is_valid(). Called with the mint lock held, so it
 * must not call back into the minter.
 *
 * Returns: (transfer full) (nullable): the GUID, or NULL with @error set.
 */
typedef gchar *(*WyreboxMailboxGuidGeneratorFunc) (gpointer user_data,
    GError **error);

/*
 * Mints mailbox identities (ADR 0008) for wyreboxd, which owns one minter.
 *
 * The minter keeps a registry of the (account, namespace kind, namespace id)
 * keys that have a MailboxIdentityAssigned record, guarded by one mint lock.
 * The constructor rebuilds it from the journal prefix that @journal_writer
 * reports as durable, keeping the first record of each key like catch-up
 * replay. Create the minter before anything else can append identities; it
 * must be the only writer of MailboxIdentityAssigned records afterwards.
 *
 * Lock order: callers may hold the delivery materialization lock or the
 * APPEND service's DuckDB connection lock when they call
 * wyrebox_mailbox_identity_minter_ensure(), never the other way round. With
 * the mint lock held the minter only takes the journal writer's append lock.
 *
 * @journal_root_dir: root of the journal @journal_writer appends to.
 * @journal_writer: (transfer none): live journal writer; a reference is kept.
 * @generator: GUID generator; only wyreboxd wires libchronoid.
 * @generator_data: (closure generator): data for @generator.
 * @generator_destroy: (nullable): frees @generator_data with the minter.
 *
 * Fails with G_IO_ERROR_INVALID_DATA when an identity record does not decode
 * or binds a GUID that an earlier record bound to another key, and with the
 * journal reader's error when the journal cannot be read.
 *
 * Returns: (transfer full): new minter, or NULL with @error set. When it
 *   fails with @error set, @generator_destroy is still called.
 */
WyreboxMailboxIdentityMinter *wyrebox_mailbox_identity_minter_new (
    const char *journal_root_dir,
    WyreboxJournalWriter *journal_writer,
    WyreboxMailboxGuidGeneratorFunc generator,
    gpointer generator_data,
    GDestroyNotify generator_destroy,
    GError **error);

/*
 * Called by the registry rebuild for every record it reads, in journal order,
 * whatever its event type, so a caller can collect what it needs from the
 * journal without reading it again (ADR 0008 item 10). Called on the
 * constructing thread with no lock held; it must not call into the minter or
 * append to the journal. @record is valid only during the call.
 */
typedef void (*WyreboxMailboxIdentityRecordObserverFunc) (
    const WyreboxJournalRecord *record,
    gpointer user_data);

/*
 * Like wyrebox_mailbox_identity_minter_new(), and also reports every record
 * the registry rebuild reads to @observer before the constructor returns.
 * When the constructor fails, @observer may already have seen part of the
 * journal.
 *
 * @observer: (nullable): called for every record the rebuild reads.
 * @observer_data: (closure observer) (transfer none): data for @observer; not
 *   kept after the constructor returns.
 */
WyreboxMailboxIdentityMinter *
wyrebox_mailbox_identity_minter_new_with_observer (
    const char *journal_root_dir,
    WyreboxJournalWriter *journal_writer,
    WyreboxMailboxGuidGeneratorFunc generator,
    gpointer generator_data,
    GDestroyNotify generator_destroy,
    WyreboxMailboxIdentityRecordObserverFunc observer,
    gpointer observer_data,
    GError **error);

/*
 * Returns the journal end offset the constructor's registry rebuild read up
 * to: every record before it was reported to the observer, and none after
 * it. It does not change after construction. Safe to call from any thread.
 */
guint64 wyrebox_mailbox_identity_minter_get_rebuild_end (
    WyreboxMailboxIdentityMinter *self);

/*
 * Makes sure the key has an identity. When the registry already holds the key
 * nothing is appended. Otherwise a new GUID is generated and appended as a
 * MailboxIdentityAssigned record with wyrebox_journal_writer_append_guarded(),
 * and the key is registered once the record is durable. Concurrent callers
 * for one key serialize on the mint lock, so exactly one record is appended.
 *
 * Fails with G_IO_ERROR_INVALID_ARGUMENT when @account_id or @namespace_id is
 * empty or not UTF-8 (DuckDB stores them as VARCHAR) or @namespace_kind is
 * unknown, and with G_IO_ERROR_BUSY when the GUID
 * cannot be generated or the record cannot be appended, so callers report a
 * temporary failure; the message keeps the original error. A generated GUID
 * that is invalid or already bound fails with G_IO_ERROR_FAILED. On failure
 * the key stays unregistered.
 *
 * Safe to call from any thread. Must not be called while holding the journal
 * writer's append lock.
 *
 * @out_appended: (out) (optional): TRUE when this call appended the record.
 * @out_guid: (out) (optional) (transfer full): the key's GUID.
 */
gboolean wyrebox_mailbox_identity_minter_ensure (
    WyreboxMailboxIdentityMinter *self,
    const gchar *account_id,
    WyreboxMailboxIdentityNamespaceKind namespace_kind,
    const gchar *namespace_id,
    gboolean *out_appended,
    gchar **out_guid,
    GError **error);

/*
 * Like wyrebox_mailbox_identity_minter_ensure(), and also reports where the
 * key's identity record is in the journal: the start offset and sequence of
 * the record this call appended, or of the key's first record, which is the
 * one catch-up replay keeps. A caller can therefore insert the identity's
 * catalog row before catch-up reaches the record, and catch-up then finds the
 * same row.
 *
 * @out_journal_offset: (out) (optional): the record's start offset.
 * @out_journal_sequence: (out) (optional): the record's sequence.
 *
 * On failure every out argument is cleared to FALSE, NULL or 0.
 */
gboolean wyrebox_mailbox_identity_minter_ensure_record (
    WyreboxMailboxIdentityMinter *self,
    const gchar *account_id,
    WyreboxMailboxIdentityNamespaceKind namespace_kind,
    const gchar *namespace_id,
    gboolean *out_appended,
    gchar **out_guid,
    guint64 *out_journal_offset,
    guint64 *out_journal_sequence,
    GError **error);

/*
 * Looks the key up in the registry without appending. Safe to call from any
 * thread.
 *
 * @out_guid: (out) (optional) (transfer full): the key's GUID when found.
 *
 * Returns: TRUE when the key has an identity.
 */
gboolean wyrebox_mailbox_identity_minter_lookup (
    WyreboxMailboxIdentityMinter *self,
    const gchar *account_id,
    WyreboxMailboxIdentityNamespaceKind namespace_kind,
    const gchar *namespace_id,
    gchar **out_guid);

G_END_DECLS
/* *INDENT-ON* */
