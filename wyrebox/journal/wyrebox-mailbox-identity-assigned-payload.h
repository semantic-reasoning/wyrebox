#pragma once

#include <glib-object.h>

/*
 * Namespace of a mailbox identity key, as in mailbox_uid_state.
 *
 * Values start at 1 so that a zero-initialized payload is rejected instead
 * of silently naming an ordinary mailbox. The values are journal wire
 * values and must not be renumbered.
 */
typedef enum
{
    WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX = 1,
    WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW = 2,
} WyreboxMailboxIdentityNamespaceKind;

/*
 * The GUID wyreboxd minted for one ordinary mailbox or derived view,
 * journaled as MailboxIdentityAssigned (ADR 0008).
 *
 * @account_id: owning account; non-empty.
 * @namespace_kind: whether @namespace_id is a mailbox_id or a view_id.
 * @namespace_id: the mailbox_id or view_id; non-empty.
 * @mailbox_guid: canonical lowercase UUIDv7 text, see
 *   wyrebox_mailbox_guid_text_is_valid().
 *
 * The payload carries no mailbox name, so it never goes stale on rename.
 *
 * Wire layout, little endian:
 *   magic "WYREMIA1" (8 bytes)
 *   u32 namespace_kind
 *   u32 length + bytes, for account_id, namespace_id, and mailbox_guid in
 *   that order. Strings carry no terminator and no embedded NUL, and no
 *   bytes may follow the last string.
 *
 * Strings are owned by the payload and released by clear().
 */
typedef struct
{
    char *account_id;
    WyreboxMailboxIdentityNamespaceKind namespace_kind;
    char *namespace_id;
    char *mailbox_guid;
} WyreboxMailboxIdentityAssignedPayload;

/* *INDENT-OFF* */
G_BEGIN_DECLS

/*
 * Returns: (nullable) (transfer none): "mailbox" or "derived_view", the
 *   spelling of the catalog's namespace_kind column, or NULL for an unknown
 *   value.
 */
const char *wyrebox_mailbox_identity_namespace_kind_to_string (
    WyreboxMailboxIdentityNamespaceKind kind);

/*
 * Returns TRUE when @text is canonical UUIDv7 text: exactly 36 characters,
 * hyphens at offsets 8, 13, 18, and 23, lowercase hexadecimal elsewhere,
 * version 7, and the RFC 9562 variant (8, 9, a, or b at offset 19). The nil
 * and max UUIDs are rejected. Does not use libchronoid. @text may be NULL.
 */
gboolean wyrebox_mailbox_guid_text_is_valid (const char *text);

void wyrebox_mailbox_identity_assigned_payload_clear (
    WyreboxMailboxIdentityAssignedPayload *payload);

/*
 * Returns: (transfer full): encoded payload, or NULL with @error set to
 *   G_IO_ERROR_INVALID_ARGUMENT when @payload is invalid.
 */
GBytes *wyrebox_mailbox_identity_assigned_payload_encode (
    const WyreboxMailboxIdentityAssignedPayload *payload,
    GError **error);

/*
 * Decodes @bytes into @out_payload, which must be zero-initialized or
 * cleared. Malformed or invalid payloads fail with G_IO_ERROR_INVALID_DATA
 * and leave @out_payload untouched.
 */
gboolean wyrebox_mailbox_identity_assigned_payload_decode (GBytes *bytes,
    WyreboxMailboxIdentityAssignedPayload *out_payload,
    GError **error);

G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (WyreboxMailboxIdentityAssignedPayload,
    wyrebox_mailbox_identity_assigned_payload_clear)

G_END_DECLS
/* *INDENT-ON* */
