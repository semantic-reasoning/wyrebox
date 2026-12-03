#include "wyrebox-mailbox-identity-assigned-payload.h"

#include <gio/gio.h>
#include <string.h>

#define MAILBOX_IDENTITY_ASSIGNED_PAYLOAD_MAGIC "WYREMIA1"
#define MAILBOX_IDENTITY_ASSIGNED_PAYLOAD_MAGIC_LEN 8
#define MAILBOX_IDENTITY_ASSIGNED_PAYLOAD_HEADER_SIZE 12
#define MAILBOX_GUID_TEXT_LEN 36

static inline void
write_u32_le (guint8 *dst, guint32 value)
{
    dst[0] = (guint8)((value >> 0) & 0xff);
    dst[1] = (guint8)((value >> 8) & 0xff);
    dst[2] = (guint8)((value >> 16) & 0xff);
    dst[3] = (guint8)((value >> 24) & 0xff);
}

static inline guint32
read_u32_le (const guint8 *buffer)
{
    return (guint32)buffer[0] |
           ((guint32)buffer[1] << 8) |
           ((guint32)buffer[2] << 16) | ((guint32)buffer[3] << 24);
}

const char *
wyrebox_mailbox_identity_namespace_kind_to_string (
    WyreboxMailboxIdentityNamespaceKind kind)
{
    switch (kind) {
    case WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX:
        return "mailbox";
    case WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW:
        return "derived_view";
    default:
        return NULL;
    }
}

static gboolean
is_lower_hex (char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

gboolean
wyrebox_mailbox_guid_text_is_valid (const char *text)
{
    if (text == NULL || strlen (text) != MAILBOX_GUID_TEXT_LEN)
        return FALSE;

    for (gsize i = 0; i < MAILBOX_GUID_TEXT_LEN; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (text[i] != '-')
                return FALSE;
        } else if (!is_lower_hex (text[i])) {
            return FALSE;
        }
    }

    /* Version 7; this also rejects the nil and max UUIDs. */
    if (text[14] != '7')
        return FALSE;

    /* RFC 9562 variant: the two high bits of octet 8 are 10. */
    return text[19] == '8' || text[19] == '9' ||
           text[19] == 'a' || text[19] == 'b';
}

static gboolean
validate_required_string (const char *field_name, const char *value,
    GIOErrorEnum code, GError **error)
{
    if (value == NULL || value[0] == '\0') {
        g_set_error (error,
            G_IO_ERROR,
            code, "MailboxIdentityAssigned payload %s is required",
            field_name);
        return FALSE;
    }

    return TRUE;
}

static gboolean
validate_payload (const WyreboxMailboxIdentityAssignedPayload *payload,
    GIOErrorEnum code, GError **error)
{
    if (payload == NULL) {
        g_set_error (error,
            G_IO_ERROR, code, "MailboxIdentityAssigned payload is required");
        return FALSE;
    }

    if (!validate_required_string ("account_id", payload->account_id, code,
        error) ||
        !validate_required_string ("namespace_id", payload->namespace_id,
        code, error))
        return FALSE;

    if (wyrebox_mailbox_identity_namespace_kind_to_string
            (payload->namespace_kind) == NULL) {
        g_set_error (error,
            G_IO_ERROR,
            code,
            "MailboxIdentityAssigned payload namespace_kind %u is unknown",
            (guint)payload->namespace_kind);
        return FALSE;
    }

    if (!wyrebox_mailbox_guid_text_is_valid (payload->mailbox_guid)) {
        g_set_error (error,
            G_IO_ERROR,
            code,
            "MailboxIdentityAssigned payload mailbox_guid is not lowercase "
            "UUIDv7 text");
        return FALSE;
    }

    return TRUE;
}

static gboolean
checked_add_string (gsize *total, const char *value, GError **error)
{
    gsize len = strlen (value);

    if (len > G_MAXUINT32 || len + sizeof (guint32) > G_MAXSIZE - *total) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_ARGUMENT,
            "MailboxIdentityAssigned payload string is too large");
        return FALSE;
    }

    *total += sizeof (guint32) + len;
    return TRUE;
}

static void
write_string (guint8 **cursor, const char *value)
{
    gsize len = strlen (value);

    write_u32_le (*cursor, (guint32)len);
    *cursor += sizeof (guint32);
    memcpy (*cursor, value, len);
    *cursor += len;
}

static gboolean
read_string (const guint8 *data, gsize size, gsize *offset, char **out_value,
    GError **error)
{
    guint32 len = 0;

    *out_value = NULL;

    if (size - *offset < sizeof (guint32)) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "MailboxIdentityAssigned payload is truncated");
        return FALSE;
    }

    len = read_u32_le (data + *offset);
    *offset += sizeof (guint32);
    if ((gsize)len > size - *offset) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "MailboxIdentityAssigned payload is truncated");
        return FALSE;
    }

    if (memchr (data + *offset, '\0', len) != NULL) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "MailboxIdentityAssigned payload string contains embedded NUL");
        return FALSE;
    }

    *out_value = g_strndup ((const char *)data + *offset, len);
    *offset += len;
    return TRUE;
}

void
wyrebox_mailbox_identity_assigned_payload_clear (
    WyreboxMailboxIdentityAssignedPayload *payload)
{
    if (payload == NULL)
        return;

    g_clear_pointer (&payload->account_id, g_free);
    g_clear_pointer (&payload->namespace_id, g_free);
    g_clear_pointer (&payload->mailbox_guid, g_free);
    payload->namespace_kind = 0;
}

GBytes *
wyrebox_mailbox_identity_assigned_payload_encode (
    const WyreboxMailboxIdentityAssignedPayload *payload, GError **error)
{
    g_autofree guint8 *data = NULL;
    guint8 *cursor = NULL;
    gsize payload_len = MAILBOX_IDENTITY_ASSIGNED_PAYLOAD_HEADER_SIZE;

    g_return_val_if_fail (error == NULL || *error == NULL, NULL);

    if (!validate_payload (payload, G_IO_ERROR_INVALID_ARGUMENT, error))
        return NULL;

    if (!checked_add_string (&payload_len, payload->account_id, error) ||
        !checked_add_string (&payload_len, payload->namespace_id, error) ||
        !checked_add_string (&payload_len, payload->mailbox_guid, error))
        return NULL;

    data = g_malloc0 (payload_len);
    memcpy (data, MAILBOX_IDENTITY_ASSIGNED_PAYLOAD_MAGIC,
        MAILBOX_IDENTITY_ASSIGNED_PAYLOAD_MAGIC_LEN);
    write_u32_le (data + MAILBOX_IDENTITY_ASSIGNED_PAYLOAD_MAGIC_LEN,
        (guint32)payload->namespace_kind);

    cursor = data + MAILBOX_IDENTITY_ASSIGNED_PAYLOAD_HEADER_SIZE;
    write_string (&cursor, payload->account_id);
    write_string (&cursor, payload->namespace_id);
    write_string (&cursor, payload->mailbox_guid);
    g_assert (cursor == data + payload_len);

    return g_bytes_new_take (g_steal_pointer (&data), payload_len);
}

gboolean
wyrebox_mailbox_identity_assigned_payload_decode (GBytes *bytes,
    WyreboxMailboxIdentityAssignedPayload *out_payload, GError **error)
{
    const guint8 *data = NULL;
    gsize size = 0;
    gsize offset = MAILBOX_IDENTITY_ASSIGNED_PAYLOAD_HEADER_SIZE;
    g_auto (WyreboxMailboxIdentityAssignedPayload) decoded = { 0 };

    g_return_val_if_fail (bytes != NULL, FALSE);
    g_return_val_if_fail (out_payload != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    data = g_bytes_get_data (bytes, &size);
    if (size < MAILBOX_IDENTITY_ASSIGNED_PAYLOAD_HEADER_SIZE) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "MailboxIdentityAssigned payload is truncated");
        return FALSE;
    }

    if (memcmp (data, MAILBOX_IDENTITY_ASSIGNED_PAYLOAD_MAGIC,
        MAILBOX_IDENTITY_ASSIGNED_PAYLOAD_MAGIC_LEN) != 0) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "invalid MailboxIdentityAssigned payload magic");
        return FALSE;
    }

    decoded.namespace_kind = (WyreboxMailboxIdentityNamespaceKind)
        read_u32_le (data + MAILBOX_IDENTITY_ASSIGNED_PAYLOAD_MAGIC_LEN);

    if (!read_string (data, size, &offset, &decoded.account_id, error) ||
        !read_string (data, size, &offset, &decoded.namespace_id, error) ||
        !read_string (data, size, &offset, &decoded.mailbox_guid, error))
        return FALSE;

    if (offset != size) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_DATA,
            "MailboxIdentityAssigned payload length is malformed");
        return FALSE;
    }

    if (!validate_payload (&decoded, G_IO_ERROR_INVALID_DATA, error))
        return FALSE;

    *out_payload = decoded;
    memset (&decoded, 0, sizeof (decoded));
    return TRUE;
}
