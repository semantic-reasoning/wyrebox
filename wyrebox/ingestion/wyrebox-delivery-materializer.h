#pragma once

#include "wyrebox-daemon-fact-mutation-request.h"
#include "wyrebox-delivery-projection.h"
#include "wyrebox-derived-view-membership-changed-payload.h"
#include "wyrebox-facts-extracted-payload.h"
#include "wyrebox-flag-changed-payload.h"
#include "wyrebox-memberships-copied-payload.h"
#include "wyrebox-memberships-expunged-payload.h"
#include "wyrebox-message-appended-payload.h"

#include <glib-object.h>

/* *INDENT-OFF* */
G_BEGIN_DECLS

#define WYREBOX_TYPE_DELIVERY_MATERIALIZER (wyrebox_delivery_materializer_get_type())

G_DECLARE_FINAL_TYPE (WyreboxDeliveryMaterializer,
    wyrebox_delivery_materializer,
    WYREBOX,
    DELIVERY_MATERIALIZER,
    GObject)

/*
 * Construct a DuckDB-backed delivery materializer for @path.
 *
 * The target database must already contain the bootstrap catalog created by the
 * schema migration layer. The materializer does not expose arbitrary SQL or own
 * schema orchestration.
 *
 * Returns: (transfer full): a non-floating GObject reference owned by the
 * caller, or NULL with @error set.
 */
WyreboxDeliveryMaterializer *wyrebox_delivery_materializer_new_duckdb (
    const gchar *path,
    GError **error);

/*
 * Apply @projection into one ordinary mailbox.
 *
 * The operation is transactional and idempotent for previously materialized
 * journal records. Previously materialized mailbox memberships keep their
 * assigned UIDs. New mailbox memberships receive monotonically increasing UIDs
 * from the current mailbox namespace uidnext in projection order.
 *
 * Errors are classified as described for
 * wyrebox_delivery_materializer_apply_to_inbox_full().
 */
gboolean wyrebox_delivery_materializer_apply_to_mailbox (
    WyreboxDeliveryMaterializer *self,
    const gchar *account_id,
    const gchar *mailbox_id,
    const gchar *imap_name,
    const WyreboxDeliveryProjectionList *projection,
    GError **error);

/*
 * Apply @projection into the INBOX of @account_id, with the same transaction,
 * idempotency and UID rules as wyrebox_delivery_materializer_apply_to_mailbox().
 *
 * The account's existing mailbox named "INBOX" is reused when present;
 * otherwise mailbox "inbox:<account_id>" is created.
 */
gboolean wyrebox_delivery_materializer_apply_to_inbox (
    WyreboxDeliveryMaterializer *self,
    const gchar *account_id,
    const WyreboxDeliveryProjectionList *projection,
    GError **error);

/*
 * Like wyrebox_delivery_materializer_apply_to_inbox(), but the materialization
 * checkpoint is only moved forward to the last record of @projection when
 * @advance_checkpoint is TRUE.
 *
 * Failures caused by the account's mailbox, UID state or record rows,
 * including DuckDB constraint violations, are reported as
 * G_IO_ERROR_INVALID_DATA and are deterministic for @account_id. Other
 * failures, such as DuckDB I/O or lock errors, use other codes. On failure
 * nothing is committed.
 *
 * Re-applying an already materialized record is idempotent only while
 * delivery-created mailbox memberships are never deleted or hidden.
 */
gboolean wyrebox_delivery_materializer_apply_to_inbox_full (
    WyreboxDeliveryMaterializer *self,
    const gchar *account_id,
    const WyreboxDeliveryProjectionList *projection,
    gboolean advance_checkpoint,
    GError **error);

/*
 * Apply the FlagChanged record at @journal_offset/@journal_sequence to the
 * system flags and user keywords of the mailbox membership it targets, in one
 * transaction. The checkpoint is moved forward to the record when
 * @advance_checkpoint is TRUE.
 *
 * A row records the journal position of the change that added its name; a
 * name already present is left untouched. Re-applying any suffix of the
 * journal's flag changes in order therefore reproduces the same rows.
 *
 * A target whose membership or UIDVALIDITY is not materialized, and DuckDB
 * constraint violations, fail with G_IO_ERROR_INVALID_DATA. Other failures,
 * such as DuckDB I/O or lock errors, use other codes. On failure nothing is
 * committed.
 *
 * @payload: (transfer none): decoded FlagChanged payload.
 */
gboolean wyrebox_delivery_materializer_apply_flag_change (
    WyreboxDeliveryMaterializer *self,
    const WyreboxFlagChangedPayload *payload,
    guint64 journal_offset,
    guint64 journal_sequence,
    gboolean advance_checkpoint,
    GError **error);

/*
 * Apply the FactInserted or FactRetracted record at
 * @journal_offset/@journal_sequence to message_facts, in one transaction. The
 * checkpoint is moved forward to the record when @advance_checkpoint is TRUE.
 *
 * A fact belongs to the account named by @mutation's scope and is identified
 * by its source ("fact-mutation:<scope>"), predicate, and arguments; its
 * fact_id is "fact:" followed by the SHA-256 of that identity. The first
 * argument names the message, and object_id is that message's raw object, or
 * empty when the account has no such materialized message.
 *
 * Inserting an active fact and retracting an inactive one change nothing.
 * Retracting sets retracted_at_unix_us to @journal_sequence; inserting a
 * retracted fact reactivates it with created_at_unix_us set to
 * @journal_sequence. Either records the journal position of the change, so
 * re-applying any suffix of the journal's fact mutations in order reproduces
 * the same rows.
 *
 * A mutation without scope or predicate, a zero @journal_sequence, and DuckDB
 * constraint violations fail with G_IO_ERROR_INVALID_DATA. Other failures,
 * such as DuckDB I/O or lock errors, use other codes. On failure nothing is
 * committed.
 *
 * @mutation: (transfer none): decoded fact mutation payload.
 */
gboolean wyrebox_delivery_materializer_apply_fact_mutation (
    WyreboxDeliveryMaterializer *self,
    const WyreboxDaemonFactMutationRequest *mutation,
    guint64 journal_offset,
    guint64 journal_sequence,
    gboolean advance_checkpoint,
    GError **error);

/*
 * Apply the FactsExtracted record at @journal_offset/@journal_sequence to
 * message_fact_extractions and message_facts, in one transaction. The
 * checkpoint is moved forward to the record when @advance_checkpoint is TRUE.
 *
 * The first FactsExtracted record for a message wins: it inserts the
 * extraction marker with its fact count and journal position, and inserts
 * each fact with fact_id built from the fact's source, predicate, and
 * arguments, created_at_unix_us set to @journal_sequence, and object_id
 * resolved from the message. Later records for the same message, including
 * re-applying the first, change nothing.
 *
 * An incomplete payload, a fact that does not name the payload's message as
 * its first argument, a zero @journal_sequence, and DuckDB constraint
 * violations fail with G_IO_ERROR_INVALID_DATA. Other failures, such as DuckDB
 * I/O or lock errors, use other codes. On failure nothing is committed.
 *
 * @payload: (transfer none): decoded FactsExtracted payload.
 */
gboolean wyrebox_delivery_materializer_apply_facts_extracted (
    WyreboxDeliveryMaterializer *self,
    const WyreboxFactsExtractedPayload *payload,
    guint64 journal_offset,
    guint64 journal_sequence,
    gboolean advance_checkpoint,
    GError **error);

/*
 * Apply the MailboxIdentityAssigned record at @journal_offset/
 * @journal_sequence to mailbox_identities, in one transaction. The checkpoint
 * is moved forward to the record when @advance_checkpoint is TRUE, also when
 * the record changes nothing.
 *
 * The first record for an (account, namespace kind, namespace id) key wins
 * (ADR 0008): it inserts the GUID with its journal position. Later records for
 * the same key, including re-applying the first, change nothing. A record for
 * a new key whose GUID is already bound to another key is corruption and fails
 * with G_IO_ERROR_INVALID_DATA. The applier never creates mailbox rows; an
 * identity may precede its mailbox.
 *
 * An incomplete payload, an unknown namespace kind, a GUID that is not
 * lowercase UUIDv7 text, a zero @journal_sequence, and DuckDB constraint
 * violations also fail with G_IO_ERROR_INVALID_DATA. Other failures, such as
 * DuckDB I/O or lock errors, use other codes. On failure nothing is
 * committed.
 *
 * @payload: (transfer none): decoded MailboxIdentityAssigned payload.
 */
gboolean wyrebox_delivery_materializer_apply_mailbox_identity_assigned (
    WyreboxDeliveryMaterializer *self,
    const WyreboxMailboxIdentityAssignedPayload *payload,
    guint64 journal_offset,
    guint64 journal_sequence,
    gboolean advance_checkpoint,
    GError **error);

/*
 * Apply the DerivedViewMembershipChanged record at
 * @journal_offset/@journal_sequence to derived_view_memberships and the
 * view's mailbox_uid_state, in one transaction. The checkpoint is moved
 * forward to the record when @advance_checkpoint is TRUE.
 *
 * A new membership is inserted with the payload's UID; an existing one takes
 * the payload's visibility and materialization time. The view's UID state is
 * created with the payload's UIDVALIDITY and its uidnext is raised to at least
 * UID + 1. Re-applying the journal's membership changes in order therefore
 * reproduces the memberships, UIDs, and UIDVALIDITY written by the derived
 * view materializer.
 *
 * A membership whose identity or UID differs from the stored row, a UID taken
 * by another membership, a UIDVALIDITY that differs from the view's, an
 * incomplete payload, and other DuckDB constraint violations fail with
 * G_IO_ERROR_INVALID_DATA. Other failures, such as DuckDB I/O or lock errors,
 * use other codes. On failure nothing is committed.
 *
 * @payload: (transfer none): decoded DerivedViewMembershipChanged payload.
 */
gboolean wyrebox_delivery_materializer_apply_membership_change (
    WyreboxDeliveryMaterializer *self,
    const WyreboxDerivedViewMembershipChangedPayload *payload,
    guint64 journal_offset,
    guint64 journal_sequence,
    gboolean advance_checkpoint,
    GError **error);

/*
 * Apply the MembershipsExpunged record at @journal_offset/@journal_sequence
 * by tombstoning each listed ordinary membership, in one transaction. The
 * checkpoint is moved forward to the record when @advance_checkpoint is TRUE.
 *
 * Each UID must already exist under the payload mailbox and UIDVALIDITY.
 * Visible rows become invisible with the record's journal position stored in
 * the tombstone columns. Re-applying the same record against a row already
 * tombstoned by that record is a no-op. A missing UID, a UIDVALIDITY
 * mismatch, and a row tombstoned by a different journal record fail with
 * G_IO_ERROR_INVALID_DATA. Other failures use other codes. On failure nothing
 * is committed.
 *
 * @payload: (transfer none): decoded MembershipsExpunged payload.
 */
gboolean wyrebox_delivery_materializer_apply_memberships_expunged (
    WyreboxDeliveryMaterializer *self,
    const WyreboxMembershipsExpungedPayload *payload,
    guint64 journal_offset,
    guint64 journal_sequence,
    gboolean advance_checkpoint,
    GError **error);

/*
 * Apply the MembershipsCopied record at @journal_offset/@journal_sequence by
 * adding one destination membership per payload item, in one transaction.
 * The checkpoint is moved forward to the record when @advance_checkpoint is
 * TRUE.
 *
 * Item i is stored with journal_item i, the payload's destination UID,
 * message id and internal date, and the membership id
 * "mailbox:<dest mailbox>:journal:<offset>:<sequence>:<item>". Its flags and
 * keywords are the payload's. The destination mailbox must be materialized
 * and its UIDVALIDITY must match the payload; its UIDNEXT becomes at least
 * the destination UID + 1. Source memberships stay visible.
 *
 * A first apply requires each source UID to exist, be visible, and reference
 * the payload message id under the payload source mailbox and UIDVALIDITY.
 * Re-applying is a no-op for an item whose destination membership id already
 * exists with the same account, mailbox, UID, message id, journal_item, and
 * journal position and is either visible or tombstoned by a later record;
 * source checks and flag inserts are skipped for it. Anything else that does
 * not match, including a destination UID owned by another membership, fails
 * with G_IO_ERROR_INVALID_DATA. Other failures use other codes. On failure
 * nothing is committed.
 *
 * @payload: (transfer none): decoded MembershipsCopied payload.
 */
gboolean wyrebox_delivery_materializer_apply_memberships_copied (
    WyreboxDeliveryMaterializer *self,
    const WyreboxMembershipsCopiedPayload *payload,
    guint64 journal_offset,
    guint64 journal_sequence,
    gboolean advance_checkpoint,
    GError **error);

/*
 * Apply the MembershipsMoved record at @journal_offset/@journal_sequence.
 * Behaves like wyrebox_delivery_materializer_apply_memberships_copied() and
 * additionally tombstones each source membership with the record's journal
 * position, like wyrebox_delivery_materializer_apply_memberships_expunged().
 * Re-applying against a source already tombstoned by this record is a no-op;
 * a source tombstoned by a different record fails with
 * G_IO_ERROR_INVALID_DATA.
 *
 * @payload: (transfer none): decoded MembershipsMoved payload (same shape as
 *   MembershipsCopied).
 */
gboolean wyrebox_delivery_materializer_apply_memberships_moved (
    WyreboxDeliveryMaterializer *self,
    const WyreboxMembershipsCopiedPayload *payload,
    guint64 journal_offset,
    guint64 journal_sequence,
    gboolean advance_checkpoint,
    GError **error);

/*
 * Apply the MessageAppended record at @journal_offset/@journal_sequence, in
 * one transaction. The checkpoint is moved forward to the record when
 * @advance_checkpoint is TRUE.
 *
 * The raw object is recorded like a delivery's: the object, the message
 * "journal:<offset>:<sequence>" and its headers are inserted when absent and
 * must match when present. The payload's destination mailbox gets one visible
 * membership "mailbox:<mailbox>:journal:<offset>:<sequence>:0" with the
 * payload's UID, internal date and journal_item 0, plus the payload's system
 * flags and user keywords. The mailbox's UIDNEXT becomes at least UID + 1 and
 * its UIDVALIDITY must match the payload.
 *
 * The destination must be an ordinary mailbox that is already materialized,
 * except that an account's never-materialized INBOX, "inbox:<account>", is
 * created like a delivery would create it. Any other missing mailbox is not
 * created.
 *
 * Re-applying is a no-op when the membership id already exists with the same
 * account, mailbox, UID, message id, journal_item, and journal position and
 * is either visible or tombstoned by a later record; flag inserts are skipped
 * for it. Anything else that does not match, including a UID owned by another
 * membership, a UIDVALIDITY mismatch, and a mailbox name owned by another
 * mailbox, fails with G_IO_ERROR_INVALID_DATA. Other failures use other
 * codes. On failure nothing is committed.
 *
 * The caller checks that the raw object exists before applying, as it does
 * for deliveries.
 *
 * @payload: (transfer none): decoded MessageAppended payload.
 */
gboolean wyrebox_delivery_materializer_apply_message_appended (
    WyreboxDeliveryMaterializer *self,
    const WyreboxMessageAppendedPayload *payload,
    guint64 journal_offset,
    guint64 journal_sequence,
    gboolean advance_checkpoint,
    GError **error);

/*
 * Returns the mailbox id an account's INBOX gets when it is first
 * materialized, "inbox:<account>".
 *
 * Returns: (transfer full): the id.
 */
gchar *wyrebox_delivery_materializer_inbox_fallback_id (
    const gchar *account_id);

/*
 * Resolves the mailbox id of @account_id's INBOX: the id of its existing
 * INBOX row, or wyrebox_delivery_materializer_inbox_fallback_id() when the
 * account has no INBOX row yet. The row named exactly `INBOX` is the INBOX;
 * without one, the single row whose name equals `INBOX` ignoring ASCII case
 * is. Visibility is not considered: a hidden or unselectable INBOX row is
 * still the INBOX, and materializing into it fails. Deliveries are
 * materialized into this id, so identities minted for an INBOX use it as
 * their namespace id.
 *
 * Fails with G_IO_ERROR_FAILED when the lookup fails and with
 * G_IO_ERROR_INVALID_DATA when the INBOX row is malformed or when, without
 * an exact `INBOX` row, several rows' names differ from it only in case.
 *
 * @out_mailbox_id: (out) (transfer full): the resolved mailbox id.
 */
gboolean wyrebox_delivery_materializer_resolve_inbox_id (
    WyreboxDeliveryMaterializer *self,
    const gchar *account_id,
    gchar **out_mailbox_id,
    GError **error);

/*
 * An (account, mailbox id) pair of one `mailboxes` row.
 */
typedef struct
{
  gchar *account_id;
  gchar *mailbox_id;
} WyreboxDeliveryMaterializerMailboxKey;

void wyrebox_delivery_materializer_mailbox_key_free (
    WyreboxDeliveryMaterializerMailboxKey *key);

G_DEFINE_AUTOPTR_CLEANUP_FUNC (WyreboxDeliveryMaterializerMailboxKey,
    wyrebox_delivery_materializer_mailbox_key_free)

/*
 * Lists every `mailboxes` row, ordered by account and mailbox id.
 *
 * Fails with G_IO_ERROR_FAILED when the query fails and with
 * G_IO_ERROR_INVALID_DATA when a row is malformed.
 *
 * @out_mailboxes: (out) (transfer full) (element-type
 *   WyreboxDeliveryMaterializerMailboxKey): the rows; the array frees its
 *   elements.
 */
gboolean wyrebox_delivery_materializer_list_mailboxes (
    WyreboxDeliveryMaterializer *self,
    GPtrArray **out_mailboxes,
    GError **error);

/*
 * Lists every `derived_views` row, ordered by account and view id, like
 * wyrebox_delivery_materializer_list_mailboxes(); each element's mailbox_id
 * holds the view id.
 *
 * @out_views: (out) (transfer full) (element-type
 *   WyreboxDeliveryMaterializerMailboxKey): the rows; the array frees its
 *   elements.
 */
gboolean wyrebox_delivery_materializer_list_derived_views (
    WyreboxDeliveryMaterializer *self,
    GPtrArray **out_views,
    GError **error);

G_END_DECLS
/* *INDENT-ON* */
