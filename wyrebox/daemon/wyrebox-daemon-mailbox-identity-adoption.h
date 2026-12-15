#pragma once

#include "wyrebox-daemon-delivery-materialization.h"
#include "wyrebox-derived-view-materializer.h"
#include "wyrebox-eml-ingestor.h"
#include "wyrebox-journal-writer.h"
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

/*
 * A #WyreboxDerivedViewIdentityFunc that gives a derived view its mailbox
 * identity (ADR 0008): it mints the identity when @user_data, the
 * #WyreboxMailboxIdentityMinter, lacks the key, and reports the key's first
 * identity record, so the derived-view materializer writes the identity row
 * as catch-up replay would. A minted identity is logged.
 *
 * The materializer calls it inside its DuckDB transaction during a refresh,
 * which runs with the delivery materialization lock held; it takes only the
 * mint lock and the journal writer's append lock, so the lock order of
 * wyrebox_mailbox_identity_minter_ensure() holds.
 *
 * Fails with the errors of wyrebox_mailbox_identity_minter_ensure_record():
 * G_IO_ERROR_BUSY when the identity cannot be appended, which fails the
 * refresh so it is retried.
 *
 * @user_data: (transfer none): the minter.
 * @out_guid: (out) (transfer full): the view's GUID; required.
 * @out_journal_offset: (out) (optional): start offset of the identity record.
 * @out_journal_sequence: (out) (optional): sequence of the identity record.
 */
gboolean wyrebox_daemon_mailbox_identity_mint_derived_view (
    const gchar *account_id,
    const gchar *view_id,
    gpointer user_data,
    gchar **out_guid,
    guint64 *out_journal_offset,
    guint64 *out_journal_sequence,
    GError **error);

/*
 * Startup adoption (ADR 0008 item 10): appends an identity for every
 * mailbox key that has none, so mailboxes created before identities existed
 * get one. The keys are every row of the catalog's mailboxes table, every
 * row of its derived_views table, then, in journal order up to the
 * journal's durable end, the INBOX of each
 * account named by a MessageDelivered record and the mailbox_id of each
 * MessageAppended record. INBOXes go through the same resolution as
 * wyrebox_daemon_mailbox_identity_mint_delivery_inbox(), so a fallback
 * "inbox:<account>" id names the account's materialized INBOX when it has
 * one. Records without an account are skipped: their INBOX rows already
 * exist. Keys that already have an identity append nothing, so a second
 * adoption appends nothing.
 *
 * Run it after the first catch-up and before anything else can append;
 * another catch-up then materializes the adopted identities. The first
 * catch-up's refresh already gives configured views their identities, so
 * adoption covers the views that were not refreshed, such as views removed
 * from the configuration or views of held accounts.
 *
 * @out_adopted: (out) (optional): the number of identities appended.
 *
 * This reads the whole journal once more after the minter's own rebuild;
 * startup should use wyrebox_daemon_mailbox_identity_adopt_scanned()
 * instead.
 * Each account's INBOX is resolved at most once.
 *
 * An INBOX the catalog cannot resolve consistently, such as several rows
 * whose names differ from INBOX only in case, gets no identity and is
 * logged as a warning; delivery materialization holds that account.
 *
 * Fails with G_IO_ERROR_INVALID_DATA for a key that can never have an
 * identity (an empty or non-UTF-8 account, mailbox or view id), and
 * otherwise with the errors of the catalog lookup, the journal reader, the
 * payload decoders and wyrebox_mailbox_identity_minter_ensure(). Identities
 * appended before a failure stay durable.
 */
gboolean wyrebox_daemon_mailbox_identity_adopt (
    WyreboxMailboxIdentityMinter *minter,
    WyreboxDaemonDeliveryMaterialization *materialization,
    WyreboxJournalWriter *writer,
    const gchar *journal_root_dir,
    guint *out_adopted,
    GError **error);

/*
 * The journal keys of startup adoption, collected while the minter's
 * registry rebuild reads the journal, so adoption need not read it again
 * (ADR 0008 item 10). Startup only; not thread-safe.
 */
typedef struct _WyreboxDaemonMailboxIdentityAdoptionScan
    WyreboxDaemonMailboxIdentityAdoptionScan;

WyreboxDaemonMailboxIdentityAdoptionScan *
wyrebox_daemon_mailbox_identity_adoption_scan_new (void);

void wyrebox_daemon_mailbox_identity_adoption_scan_free (
    WyreboxDaemonMailboxIdentityAdoptionScan *scan);

G_DEFINE_AUTOPTR_CLEANUP_FUNC (WyreboxDaemonMailboxIdentityAdoptionScan,
    wyrebox_daemon_mailbox_identity_adoption_scan_free)

/*
 * A #WyreboxMailboxIdentityRecordObserverFunc that collects adoption keys:
 * pass it with the scan as observer data to
 * wyrebox_mailbox_identity_minter_new_with_observer(). It records the
 * account INBOX of each MessageDelivered record with an account and the
 * mailbox of each MessageAppended record, each key once, in journal order,
 * and where the last record it saw is. A payload that does not decode is
 * kept as the scan's error and ends the collection; adoption reports it.
 *
 * @user_data: (transfer none): the #WyreboxDaemonMailboxIdentityAdoptionScan.
 */
void wyrebox_daemon_mailbox_identity_adoption_scan_observe (
    const WyreboxJournalRecord *record,
    gpointer user_data);

/*
 * Like wyrebox_daemon_mailbox_identity_adopt(), with the same keys, order
 * and result, but takes the journal keys up to the minter's rebuild end
 * (wyrebox_mailbox_identity_minter_get_rebuild_end()) from @scan instead of
 * reading the journal. It then re-validates the last record the rebuild
 * read and reads only the records appended after it, such as identities a
 * catch-up's refresh minted; when nothing was appended it opens no reader.
 * The scan's decode error fails adoption after the keys collected before it
 * are adopted, as a whole-journal read would. @scan is not consumed.
 *
 * @scan: (transfer none): the scan that observed @minter's rebuild.
 *
 * Fails with the errors of wyrebox_daemon_mailbox_identity_adopt(), and
 * also with G_IO_ERROR_INVALID_ARGUMENT when @scan cannot have observed
 * @minter's rebuild: it saw no record although the rebuild read some, or
 * its last record lies at or past the rebuild end. When the last record the
 * rebuild read no longer validates, it fails with the journal reader's
 * checkpoint error.
 */
gboolean wyrebox_daemon_mailbox_identity_adopt_scanned (
    WyreboxMailboxIdentityMinter *minter,
    WyreboxDaemonDeliveryMaterialization *materialization,
    WyreboxJournalWriter *writer,
    const gchar *journal_root_dir,
    WyreboxDaemonMailboxIdentityAdoptionScan *scan,
    guint *out_adopted,
    GError **error);

G_END_DECLS
/* *INDENT-ON* */
