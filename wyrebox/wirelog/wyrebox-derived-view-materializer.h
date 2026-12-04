#pragma once

#include "wyrebox-journal-writer.h"
#include "wyrebox-wirelog-derived-membership.h"

#include <glib-object.h>

/* *INDENT-OFF* */
G_BEGIN_DECLS

#define WYREBOX_TYPE_DERIVED_VIEW_MATERIALIZER (wyrebox_derived_view_materializer_get_type())

G_DECLARE_FINAL_TYPE (WyreboxDerivedViewMaterializer,
    wyrebox_derived_view_materializer,
    WYREBOX,
    DERIVED_VIEW_MATERIALIZER,
    GObject)

typedef struct
{
  gchar *account_id;
  gchar *view_id;
  gchar *message_id;
  gchar *membership_id;
  gchar *rule_version_hash;
  guint64 uid;
  guint64 uidvalidity;
  gboolean is_visible;
  guint64 materialized_at_unix_us;
} WyreboxDerivedViewMembershipChange;

void wyrebox_derived_view_membership_change_clear (
    WyreboxDerivedViewMembershipChange *change);

void wyrebox_derived_view_membership_change_free (
    WyreboxDerivedViewMembershipChange *change);

/*
 * Appends already-committed derived view membership changes to @writer in
 * @changes order.
 *
 * This helper is intentionally outside the materializer's DuckDB transaction:
 * callers should invoke it only after the projection commit succeeds. Journal
 * append or payload encode failure is reported as FALSE with @error set, and no
 * DuckDB rollback or materializer repair is attempted. These records are an
 * audit/change stream for committed projection changes; they are not the sole
 * canonical rebuild source for derived view state.
 */
gboolean wyrebox_derived_view_membership_changes_append_journal (
    GPtrArray *changes,
    WyreboxJournalWriter *writer,
    GError **error);

WyreboxDerivedViewMaterializer *wyrebox_derived_view_materializer_new_duckdb (
    const gchar *path,
    GError **error);

/*
 * Supplies the mailbox identity of a derived view (ADR 0008): its GUID and
 * the start offset and sequence of its MailboxIdentityAssigned record, which
 * must already be durable. wyreboxd mints the identity here when its minter
 * lacks the key. Called inside the materializer's DuckDB transaction, before
 * the view's derived_views row is written. A failure aborts the operation
 * with the function's error and rolls the transaction back.
 *
 * @out_guid: (out) (transfer full): the lowercase UUIDv7 GUID.
 */
typedef gboolean (*WyreboxDerivedViewIdentityFunc) (const gchar *account_id,
    const gchar *view_id,
    gpointer user_data,
    gchar **out_guid,
    guint64 *out_journal_offset,
    guint64 *out_journal_sequence,
    GError **error);

/*
 * Installs @func, which every operation that writes a derived_views row
 * calls first. The view's mailbox_identities row is then written in the same
 * transaction at the reported journal position, as catch-up replay would
 * write it, unless the view already has a row with the same GUID. A row with
 * another GUID fails with G_IO_ERROR_INVALID_DATA, as does a GUID that is
 * bound to another mailbox; an invalid GUID or a zero sequence from @func
 * fails with G_IO_ERROR_FAILED. Without a function no identity row is
 * written.
 *
 * Install the function before @self is shared: it is read without a lock.
 * Only a caller whose operations are serialized with catch-up replay may
 * install one, because the row is written on the materializer's own
 * connection while catch-up writes the same table on another (ADR 0008).
 *
 * @func: (nullable): the identity function, or NULL to remove it.
 * @user_data: (closure func): data for @func; owned by @self when @destroy
 *   is set.
 * @destroy: (nullable): frees @user_data when the function is replaced or
 *   @self is finalized. Installing the same @user_data again with a @destroy
 *   frees it; pass a new reference instead.
 */
void wyrebox_derived_view_materializer_set_identity_func (
    WyreboxDerivedViewMaterializer *self,
    WyreboxDerivedViewIdentityFunc func,
    gpointer user_data,
    GDestroyNotify destroy);

/*
 * A message is a view member only while mailbox_memberships has at least one
 * visible row for the same account and message. Apply skips an ineligible
 * message and does not assign it a virtual UID. Refresh hides an existing
 * derived row in place, keeping that UID and the view UIDVALIDITY, and
 * restores the same UID when a visible ordinary membership returns.
 */
gboolean wyrebox_derived_view_materializer_apply_memberships (
    WyreboxDerivedViewMaterializer *self,
    const gchar *account_id,
    const gchar *view_id,
    const gchar *imap_name,
    const gchar *definition_ref,
    const gchar *rule_version_hash,
    guint64 materialized_at_unix_us,
    GPtrArray *memberships,
    GError **error);

/*
 * The @out_changes families below treat @out_changes as an owned in/out slot:
 * it must point to a valid #GPtrArray pointer (%NULL or owned), and any existing
 * value is unreffed and cleared before the operation. On success it receives a
 * caller-owned change array; on failure or EOF it is left %NULL so stale changes
 * never survive a failed refresh.
 */
gboolean wyrebox_derived_view_materializer_apply_memberships_with_changes (
    WyreboxDerivedViewMaterializer *self,
    const gchar *account_id,
    const gchar *view_id,
    const gchar *imap_name,
    const gchar *definition_ref,
    const gchar *rule_version_hash,
    guint64 materialized_at_unix_us,
    GPtrArray *memberships,
    GPtrArray **out_changes,
    GError **error);

gboolean wyrebox_derived_view_materializer_refresh_memberships (
    WyreboxDerivedViewMaterializer *self,
    const gchar *account_id,
    const gchar *view_id,
    const gchar *imap_name,
    const gchar *definition_ref,
    const gchar *rule_version_hash,
    guint64 materialized_at_unix_us,
    GPtrArray *memberships,
    GError **error);

gboolean wyrebox_derived_view_materializer_refresh_memberships_with_changes (
    WyreboxDerivedViewMaterializer *self,
    const gchar *account_id,
    const gchar *view_id,
    const gchar *imap_name,
    const gchar *definition_ref,
    const gchar *rule_version_hash,
    guint64 materialized_at_unix_us,
    GPtrArray *memberships,
    GPtrArray **out_changes,
    GError **error);

gboolean wyrebox_derived_view_materializer_refresh_current_rule_version_with_changes (
    WyreboxDerivedViewMaterializer *self,
    const gchar *account_id,
    const gchar *view_id,
    const gchar *imap_name,
    const gchar *definition_ref,
    const gchar *rule_version_hash,
    guint64 materialized_at_unix_us,
    GPtrArray *memberships,
    GPtrArray **out_changes,
    GError **error);

/*
 * Refreshes the membership of only the messages in @message_ids, a
 * NULL-terminated list, under @rule_version_hash. Each listed message is
 * visible exactly when @memberships names it and it has a visible ordinary
 * membership: new members get the next UID,
 * returning members keep their UID, and members not in @memberships are
 * hidden. Visible memberships of a listed message under another rule version
 * are hidden. Memberships of other messages are left unchanged.
 *
 * Every membership must name @view_id and a listed message; otherwise the
 * call fails with G_IO_ERROR_INVALID_ARGUMENT and changes nothing. The view
 * and its UID state are created when missing, even for an empty list.
 * @out_changes follows the rules described above.
 */
gboolean
wyrebox_derived_view_materializer_refresh_message_memberships_with_changes (
    WyreboxDerivedViewMaterializer *self,
    const gchar *account_id,
    const gchar *view_id,
    const gchar *imap_name,
    const gchar *definition_ref,
    const gchar *rule_version_hash,
    guint64 materialized_at_unix_us,
    const gchar *const *message_ids,
    GPtrArray *memberships,
    GPtrArray **out_changes,
    GError **error);

G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (WyreboxDerivedViewMembershipChange,
    wyrebox_derived_view_membership_change_clear)

G_END_DECLS
/* *INDENT-ON* */
