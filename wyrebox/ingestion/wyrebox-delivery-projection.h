#pragma once

#include "wyrebox-daemon-fact-mutation-request.h"
#include "wyrebox-derived-view-membership-changed-payload.h"
#include "wyrebox-facts-extracted-payload.h"
#include "wyrebox-flag-changed-payload.h"
#include "wyrebox-journal-reader.h"
#include "wyrebox-local-object-store.h"
#include "wyrebox-mailbox-identity-assigned-payload.h"
#include "wyrebox-memberships-copied-payload.h"
#include "wyrebox-memberships-expunged-payload.h"
#include "wyrebox-message-appended-payload.h"

#include <glib-object.h>

/* *INDENT-OFF* */
G_BEGIN_DECLS

#define WYREBOX_TYPE_DELIVERY_PROJECTION (wyrebox_delivery_projection_get_type())

G_DECLARE_FINAL_TYPE (WyreboxDeliveryProjection,
    wyrebox_delivery_projection,
    WYREBOX,
    DELIVERY_PROJECTION,
    GObject)

typedef struct
{
  /*
   * Journal location of the MessageDelivered, FlagChanged, FactInserted,
   * FactRetracted, FactsExtracted, DerivedViewMembershipChanged,
   * MembershipsExpunged, MembershipsCopied, MembershipsMoved,
   * MessageAppended, or MailboxIdentityAssigned record.
   */
  guint64 journal_offset;
  guint64 journal_sequence;

  /*
   * Immutable raw object reference for the delivered RFC 5322 bytes.
   *
   * Ownership: owned by this record and cleared by
   * wyrebox_delivery_projection_record_clear(). When accessed through
   * WyreboxDeliveryProjectionList, this pointer is borrowed and valid until the
   * list is cleared or the record is removed from the list.
   */
  char *object_key;

  /*
   * Account the delivery was routed to, or NULL for payloads written before
   * account identity was journaled.
   *
   * Ownership: owned by this record and cleared by
   * wyrebox_delivery_projection_record_clear(). When accessed through
   * WyreboxDeliveryProjectionList, this pointer is borrowed and valid until the
   * list is cleared or the record is removed from the list.
   */
  char *account_identity;

  /*
   * Stored metadata from the MessageDelivered payload.
   */
  guint64 size_bytes;
  guint64 internal_date_unix_us;
  guint duplicate_message_id_count;
  char *rfc_message_id;
  char *subject;
  char *from;
  char *to;
  char *cc;
  char *bcc;
  char *date_raw;
  gboolean message_id_span_valid;
  guint64 message_id_span_start;
  guint64 message_id_span_end;
  gboolean subject_span_valid;
  guint64 subject_span_start;
  guint64 subject_span_end;

  /*
   * Decoded payload when the entry is a FlagChanged record, or NULL for a
   * MessageDelivered record. A flag change has no object key or delivery
   * metadata; @account_identity is its payload's account.
   *
   * Ownership: owned by this record and cleared by
   * wyrebox_delivery_projection_record_clear().
   */
  WyreboxFlagChangedPayload *flag_change;

  /*
   * Decoded payload when the entry is a FactInserted or FactRetracted record,
   * or NULL otherwise. A fact mutation has no object key or delivery
   * metadata; @account_identity is its scope.
   *
   * Ownership: owned by this record and cleared by
   * wyrebox_delivery_projection_record_clear().
   */
  WyreboxDaemonFactMutationRequest *fact_mutation;

  /*
   * Decoded payload when the entry is a FactsExtracted record, or NULL
   * otherwise. @account_identity is its payload's account.
   *
   * Ownership: owned by this record and cleared by
   * wyrebox_delivery_projection_record_clear().
   */
  WyreboxFactsExtractedPayload *facts_extracted;

  /*
   * Decoded payload when the entry is a DerivedViewMembershipChanged record,
   * or NULL otherwise. @account_identity is its payload's account.
   *
   * Ownership: owned by this record and cleared by
   * wyrebox_delivery_projection_record_clear().
   */
  WyreboxDerivedViewMembershipChangedPayload *membership_change;

  /*
   * Decoded payload when the entry is a MembershipsExpunged record, or NULL
   * otherwise. @account_identity is its payload's account.
   *
   * Ownership: owned by this record and cleared by
   * wyrebox_delivery_projection_record_clear().
   */
  WyreboxMembershipsExpungedPayload *memberships_expunged;

  /*
   * Decoded payload when the entry is a MembershipsCopied or MembershipsMoved
   * record, or NULL otherwise. @account_identity is its payload's account.
   * @memberships_move is TRUE for MembershipsMoved (source memberships are
   * tombstoned) and FALSE for MembershipsCopied.
   *
   * Ownership: owned by this record and cleared by
   * wyrebox_delivery_projection_record_clear().
   */
  WyreboxMembershipsCopiedPayload *memberships_copied;
  gboolean memberships_move;

  /*
   * Decoded payload when the entry is a MessageAppended record, or NULL
   * otherwise. Unlike the other mutations an append has a raw object, so
   * @object_key, @account_identity, @size_bytes, @internal_date_unix_us and
   * the header fields above are copied from the payload and
   * wyrebox_delivery_projection_check_record_object() works on it. It is not
   * a delivery: wyrebox_delivery_projection_record_is_delivery() is FALSE.
   *
   * Ownership: owned by this record and cleared by
   * wyrebox_delivery_projection_record_clear().
   */
  WyreboxMessageAppendedPayload *message_appended;

  /*
   * Decoded payload when the entry is a MailboxIdentityAssigned record, or
   * NULL otherwise. It has no object key or delivery metadata;
   * @account_identity is its payload's account.
   *
   * Ownership: owned by this record and cleared by
   * wyrebox_delivery_projection_record_clear().
   */
  WyreboxMailboxIdentityAssignedPayload *mailbox_identity;
} WyreboxDeliveryProjectionRecord;

/*
 * A mutable ordered list of projected delivered messages.
 *
 * Ownership: the list owns @records and every contained
 * WyreboxDeliveryProjectionRecord. Entries returned from @records are borrowed
 * while they remain in the list. Clear the list with
 * wyrebox_delivery_projection_list_clear() or g_auto().
 */
typedef struct
{
  GPtrArray *records;
} WyreboxDeliveryProjectionList;

void wyrebox_delivery_projection_record_clear (
    WyreboxDeliveryProjectionRecord *record);

/*
 * Clears owned list storage and all contained records.
 */
void wyrebox_delivery_projection_list_clear (
    WyreboxDeliveryProjectionList *projection);

G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (WyreboxDeliveryProjectionRecord,
    wyrebox_delivery_projection_record_clear)

G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (WyreboxDeliveryProjectionList,
    wyrebox_delivery_projection_list_clear)

/*
 * @journal_reader: (transfer none): replay reader from which MessageDelivered
 *   records are consumed through EOF.
 * @object_store: (transfer none): immutable object store used to verify that
 *   referenced objects exist.
 *
 * Returns: (transfer full): projection component holding references to both
 *   dependencies.
 */
WyreboxDeliveryProjection *wyrebox_delivery_projection_new (
    WyreboxJournalReader *journal_reader,
    WyreboxLocalObjectStore *object_store);

/*
 * Replays MessageDelivered records from the reader's current position through
 * EOF into an owned result list and checks every referenced raw object with
 * wyrebox_delivery_projection_check_record_object().
 *
 * @out_projection must be zero-initialized or already managed by
 * wyrebox_delivery_projection_list_clear(); any previous contents are cleared
 * before replay starts. On failure, partial projection contents are cleared and
 * @out_projection records is set to NULL.
 */
gboolean wyrebox_delivery_projection_replay_all (
    WyreboxDeliveryProjection *self,
    WyreboxDeliveryProjectionList *out_projection,
    GError **error);

/*
 * Like wyrebox_delivery_projection_replay_all() but reads and decodes the
 * records without reading their raw objects, so callers can check objects
 * per record with wyrebox_delivery_projection_check_record_object().
 */
gboolean wyrebox_delivery_projection_replay_records (
    WyreboxDeliveryProjection *self,
    WyreboxDeliveryProjectionList *out_projection,
    GError **error);

/*
 * Like wyrebox_delivery_projection_replay_records() but also projects, in
 * journal order with the deliveries, FlagChanged records as entries whose
 * @flag_change is set, FactInserted/FactRetracted records as entries whose
 * @fact_mutation is set, FactsExtracted records as entries whose
 * @facts_extracted is set, and DerivedViewMembershipChanged records as entries
 * whose @membership_change is set, MembershipsExpunged records as entries
 * whose @memberships_expunged is set, and MembershipsCopied/MembershipsMoved
 * records as entries whose @memberships_copied is set, MessageAppended
 * records as entries whose @message_appended is set, and
 * MailboxIdentityAssigned records as entries whose @mailbox_identity is set.
 * A payload that fails to decode, or a fact payload whose mutation does not
 * match its event type, fails the replay with G_IO_ERROR_INVALID_DATA.
 */
gboolean wyrebox_delivery_projection_replay_records_with_mutations (
    WyreboxDeliveryProjection *self,
    WyreboxDeliveryProjectionList *out_projection,
    GError **error);

/*
 * Returns TRUE when @record projects a MessageDelivered record, which has a
 * raw object, rather than a flag change, fact mutation, fact extraction,
 * derived view membership change, membership move, MessageAppended, or
 * MailboxIdentityAssigned record.
 */
gboolean wyrebox_delivery_projection_record_is_delivery (
    const WyreboxDeliveryProjectionRecord *record);

/*
 * Checks the raw object @record references.
 *
 * A missing object, a size or SHA-256 mismatch, or an invalid key does not
 * change on retry and fails with G_IO_ERROR_INVALID_DATA. Any other read
 * failure keeps the object store's domain and code, so callers can treat it
 * as transient.
 *
 * @object_store: (transfer none): store holding the raw object.
 * @record: (transfer none): projected delivery whose object is checked.
 */
gboolean wyrebox_delivery_projection_check_record_object (
    WyreboxLocalObjectStore *object_store,
    const WyreboxDeliveryProjectionRecord *record,
    GError **error);

G_END_DECLS
/* *INDENT-ON* */
