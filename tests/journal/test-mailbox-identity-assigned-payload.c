#include "wyrebox-mailbox-identity-assigned-payload.h"

#include <gio/gio.h>
#include <glib.h>
#include <string.h>

#define VALID_GUID "01890a5d-ac96-774b-bcce-b302099a8057"
#define PAYLOAD_MAGIC "WYREMIA1"

static WyreboxMailboxIdentityAssignedPayload
valid_payload (void)
{
    return (WyreboxMailboxIdentityAssignedPayload) {
               .account_id = (char *)"account-1",
               .namespace_kind = WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
               .namespace_id = (char *)"inbox:account-1",
               .mailbox_guid = (char *)VALID_GUID,
    };
}

static void
append_u32_le (GByteArray *buffer, guint32 value)
{
    guint8 bytes[4] = {
        (guint8)(value & 0xff),
        (guint8)((value >> 8) & 0xff),
        (guint8)((value >> 16) & 0xff),
        (guint8)((value >> 24) & 0xff),
    };

    g_byte_array_append (buffer, bytes, sizeof (bytes));
}

static void
append_string (GByteArray *buffer, const char *value, gsize len)
{
    append_u32_le (buffer, (guint32)len);
    g_byte_array_append (buffer, (const guint8 *)value, (guint)len);
}

/* Hand-built payload bytes, so decode is tested without the encoder. */
static GBytes *
build_bytes (const char *magic, guint32 namespace_kind,
    const char *account_id, const char *namespace_id, const char *guid)
{
    GByteArray *buffer = g_byte_array_new ();

    g_byte_array_append (buffer, (const guint8 *)magic, 8);
    append_u32_le (buffer, namespace_kind);
    append_string (buffer, account_id, strlen (account_id));
    append_string (buffer, namespace_id, strlen (namespace_id));
    append_string (buffer, guid, strlen (guid));
    return g_byte_array_free_to_bytes (buffer);
}

static GBytes *
build_valid_bytes_with_guid (const char *guid)
{
    return build_bytes (PAYLOAD_MAGIC,
               WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, "account-1",
               "inbox:account-1", guid);
}

static void
assert_encode_fails (const WyreboxMailboxIdentityAssignedPayload *payload)
{
    g_autoptr (GError) error = NULL;
    g_autoptr (GBytes) encoded = NULL;

    encoded = wyrebox_mailbox_identity_assigned_payload_encode (payload,
            &error);
    g_assert_null (encoded);
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
}

static void
assert_decode_fails_invalid_data (GBytes *bytes)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxMailboxIdentityAssignedPayload) decoded = { 0 };

    g_assert_false (wyrebox_mailbox_identity_assigned_payload_decode (bytes,
        &decoded, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_assert_null (decoded.account_id);
    g_assert_null (decoded.namespace_id);
    g_assert_null (decoded.mailbox_guid);
    g_assert_cmpint (decoded.namespace_kind, ==, 0);
}

static void
assert_round_trip (const WyreboxMailboxIdentityAssignedPayload *payload)
{
    g_autoptr (GError) error = NULL;
    g_autoptr (GBytes) encoded = NULL;
    g_autoptr (GBytes) expected = NULL;
    g_auto (WyreboxMailboxIdentityAssignedPayload) decoded = { 0 };

    encoded = wyrebox_mailbox_identity_assigned_payload_encode (payload,
            &error);
    g_assert_no_error (error);
    g_assert_nonnull (encoded);

    expected = build_bytes (PAYLOAD_MAGIC, (guint32)payload->namespace_kind,
            payload->account_id, payload->namespace_id, payload->mailbox_guid);
    g_assert_true (g_bytes_equal (encoded, expected));

    g_assert_true (wyrebox_mailbox_identity_assigned_payload_decode (encoded,
        &decoded, &error));
    g_assert_no_error (error);
    g_assert_cmpstr (decoded.account_id, ==, payload->account_id);
    g_assert_cmpint (decoded.namespace_kind, ==, payload->namespace_kind);
    g_assert_cmpstr (decoded.namespace_id, ==, payload->namespace_id);
    g_assert_cmpstr (decoded.mailbox_guid, ==, payload->mailbox_guid);
}

/* An invalid GUID fails both encode and decode. */
static void
assert_guid_rejected (const char *guid)
{
    WyreboxMailboxIdentityAssignedPayload payload = valid_payload ();
    g_autoptr (GBytes) bytes = NULL;

    g_assert_false (wyrebox_mailbox_guid_text_is_valid (guid));

    payload.mailbox_guid = (char *)guid;
    assert_encode_fails (&payload);

    bytes = build_valid_bytes_with_guid (guid);
    assert_decode_fails_invalid_data (bytes);
}

static void
test_round_trip_mailbox (void)
{
    WyreboxMailboxIdentityAssignedPayload payload = valid_payload ();

    assert_round_trip (&payload);
}

static void
test_round_trip_derived_view (void)
{
    WyreboxMailboxIdentityAssignedPayload payload = valid_payload ();

    payload.namespace_kind = WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW;
    payload.namespace_id = (char *)"view-important";
    payload.mailbox_guid = (char *)"01890a5d-ac96-7a4b-8cce-b302099a8057";
    assert_round_trip (&payload);
}

static void
test_namespace_kind_to_string (void)
{
    g_assert_cmpstr (wyrebox_mailbox_identity_namespace_kind_to_string
            (WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX), ==, "mailbox");
    g_assert_cmpstr (wyrebox_mailbox_identity_namespace_kind_to_string
            (WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW), ==,
        "derived_view");
    g_assert_null (wyrebox_mailbox_identity_namespace_kind_to_string (0));
    g_assert_null (wyrebox_mailbox_identity_namespace_kind_to_string (3));
}

static void
test_accepts_every_rfc9562_variant (void)
{
    static const char *guids[] = {
        "01890a5d-ac96-774b-8cce-b302099a8057",
        "01890a5d-ac96-774b-9cce-b302099a8057",
        "01890a5d-ac96-774b-acce-b302099a8057",
        "01890a5d-ac96-774b-bcce-b302099a8057",
        "00000000-0000-7000-8000-000000000000",
        "ffffffff-ffff-7fff-bfff-ffffffffffff",
    };

    for (gsize index = 0; index < G_N_ELEMENTS (guids); index++) {
        WyreboxMailboxIdentityAssignedPayload payload = valid_payload ();

        g_assert_true (wyrebox_mailbox_guid_text_is_valid (guids[index]));
        payload.mailbox_guid = (char *)guids[index];
        assert_round_trip (&payload);
    }
}

static void
test_rejects_uppercase_guid (void)
{
    assert_guid_rejected ("01890A5D-AC96-774B-BCCE-B302099A8057");
    assert_guid_rejected ("01890a5d-ac96-774B-bcce-b302099a8057");
}

static void
test_rejects_nil_guid (void)
{
    assert_guid_rejected ("00000000-0000-0000-0000-000000000000");
}

static void
test_rejects_max_guid (void)
{
    assert_guid_rejected ("ffffffff-ffff-ffff-ffff-ffffffffffff");
}

static void
test_rejects_non_v7_guid (void)
{
    /* Version 4 and version 8 with a valid variant. */
    assert_guid_rejected ("01890a5d-ac96-474b-bcce-b302099a8057");
    assert_guid_rejected ("01890a5d-ac96-874b-bcce-b302099a8057");
}

static void
test_rejects_bad_variant_guid (void)
{
    assert_guid_rejected ("01890a5d-ac96-774b-0cce-b302099a8057");
    assert_guid_rejected ("01890a5d-ac96-774b-7cce-b302099a8057");
    assert_guid_rejected ("01890a5d-ac96-774b-ccce-b302099a8057");
    assert_guid_rejected ("01890a5d-ac96-774b-fcce-b302099a8057");
}

static void
test_rejects_malformed_guid_text (void)
{
    /* Length. */
    assert_guid_rejected ("");
    assert_guid_rejected ("01890a5d-ac96-774b-bcce-b302099a805");
    assert_guid_rejected ("01890a5d-ac96-774b-bcce-b302099a80570");
    /* Hyphen positions. */
    assert_guid_rejected ("01890a5dac96-774b-bcce-b302099a8057-");
    assert_guid_rejected ("01890a5d-ac967-74b-bcce-b302099a8057");
    assert_guid_rejected ("01890a5d-ac96-774b-bcceb-302099a8057");
    /* Non-hex characters. */
    assert_guid_rejected ("01890a5g-ac96-774b-bcce-b302099a8057");
    assert_guid_rejected ("{1890a5d-ac96-774b-bcce-b302099a8057");
}

static void
test_validator_rejects_null (void)
{
    WyreboxMailboxIdentityAssignedPayload payload = valid_payload ();

    g_assert_false (wyrebox_mailbox_guid_text_is_valid (NULL));
    payload.mailbox_guid = NULL;
    assert_encode_fails (&payload);
}

static void
test_rejects_missing_fields_on_encode (void)
{
    WyreboxMailboxIdentityAssignedPayload payload = valid_payload ();

    assert_encode_fails (NULL);

    payload.account_id = NULL;
    assert_encode_fails (&payload);
    payload.account_id = (char *)"";
    assert_encode_fails (&payload);

    payload = valid_payload ();
    payload.namespace_id = NULL;
    assert_encode_fails (&payload);
    payload.namespace_id = (char *)"";
    assert_encode_fails (&payload);
}

static void
test_rejects_unknown_namespace_kind (void)
{
    static const guint32 kinds[] = { 0, 3, G_MAXUINT32 };

    for (gsize index = 0; index < G_N_ELEMENTS (kinds); index++) {
        WyreboxMailboxIdentityAssignedPayload payload = valid_payload ();
        g_autoptr (GBytes) bytes = NULL;

        payload.namespace_kind =
            (WyreboxMailboxIdentityNamespaceKind)kinds[index];
        assert_encode_fails (&payload);

        bytes = build_bytes (PAYLOAD_MAGIC, kinds[index], "account-1",
                "inbox:account-1", VALID_GUID);
        assert_decode_fails_invalid_data (bytes);
    }
}

static void
test_rejects_empty_strings_on_decode (void)
{
    g_autoptr (GBytes) empty_account = NULL;
    g_autoptr (GBytes) empty_namespace = NULL;

    empty_account = build_bytes (PAYLOAD_MAGIC,
            WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, "", "inbox:account-1",
            VALID_GUID);
    assert_decode_fails_invalid_data (empty_account);

    empty_namespace = build_bytes (PAYLOAD_MAGIC,
            WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, "account-1", "",
            VALID_GUID);
    assert_decode_fails_invalid_data (empty_namespace);
}

static void
test_rejects_bad_magic (void)
{
    g_autoptr (GBytes) bytes = NULL;

    bytes = build_bytes ("WYREMIA2",
            WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, "account-1",
            "inbox:account-1", VALID_GUID);
    assert_decode_fails_invalid_data (bytes);
}

static void
test_rejects_truncated_and_trailing (void)
{
    g_autoptr (GBytes) valid = build_valid_bytes_with_guid (VALID_GUID);
    gsize size = 0;
    const guint8 *data = g_bytes_get_data (valid, &size);
    g_autoptr (GByteArray) trailing = g_byte_array_new ();
    g_autoptr (GBytes) trailing_bytes = NULL;

    for (gsize len = 0; len < size; len++) {
        g_autoptr (GBytes) truncated = g_bytes_new (data, len);

        assert_decode_fails_invalid_data (truncated);
    }

    g_byte_array_append (trailing, data, (guint)size);
    g_byte_array_append (trailing, (const guint8 *)"x", 1);
    trailing_bytes = g_bytes_new (trailing->data, trailing->len);
    assert_decode_fails_invalid_data (trailing_bytes);
}

static void
test_rejects_embedded_nul (void)
{
    GByteArray *buffer = g_byte_array_new ();
    g_autoptr (GBytes) bytes = NULL;

    g_byte_array_append (buffer, (const guint8 *)PAYLOAD_MAGIC, 8);
    append_u32_le (buffer, WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX);
    append_string (buffer, "acc\0unt", 7);
    append_string (buffer, "inbox:account-1", strlen ("inbox:account-1"));
    append_string (buffer, VALID_GUID, strlen (VALID_GUID));
    bytes = g_byte_array_free_to_bytes (buffer);

    assert_decode_fails_invalid_data (bytes);
}

int
main (int argc, char **argv)
{
    g_test_init (&argc, &argv, NULL);

    g_test_add_func ("/mailbox-identity-assigned-payload/round-trip-mailbox",
        test_round_trip_mailbox);
    g_test_add_func
        ("/mailbox-identity-assigned-payload/round-trip-derived-view",
        test_round_trip_derived_view);
    g_test_add_func
        ("/mailbox-identity-assigned-payload/namespace-kind-to-string",
        test_namespace_kind_to_string);
    g_test_add_func
        ("/mailbox-identity-assigned-payload/accepts-every-rfc9562-variant",
        test_accepts_every_rfc9562_variant);
    g_test_add_func (
        "/mailbox-identity-assigned-payload/rejects-uppercase-guid",
        test_rejects_uppercase_guid);
    g_test_add_func ("/mailbox-identity-assigned-payload/rejects-nil-guid",
        test_rejects_nil_guid);
    g_test_add_func ("/mailbox-identity-assigned-payload/rejects-max-guid",
        test_rejects_max_guid);
    g_test_add_func ("/mailbox-identity-assigned-payload/rejects-non-v7-guid",
        test_rejects_non_v7_guid);
    g_test_add_func
        ("/mailbox-identity-assigned-payload/rejects-bad-variant-guid",
        test_rejects_bad_variant_guid);
    g_test_add_func
        ("/mailbox-identity-assigned-payload/rejects-malformed-guid-text",
        test_rejects_malformed_guid_text);
    g_test_add_func (
        "/mailbox-identity-assigned-payload/validator-rejects-null",
        test_validator_rejects_null);
    g_test_add_func
        ("/mailbox-identity-assigned-payload/rejects-missing-fields-on-encode",
        test_rejects_missing_fields_on_encode);
    g_test_add_func
        ("/mailbox-identity-assigned-payload/rejects-unknown-namespace-kind",
        test_rejects_unknown_namespace_kind);
    g_test_add_func
        ("/mailbox-identity-assigned-payload/rejects-empty-strings-on-decode",
        test_rejects_empty_strings_on_decode);
    g_test_add_func ("/mailbox-identity-assigned-payload/rejects-bad-magic",
        test_rejects_bad_magic);
    g_test_add_func
        ("/mailbox-identity-assigned-payload/rejects-truncated-and-trailing",
        test_rejects_truncated_and_trailing);
    g_test_add_func ("/mailbox-identity-assigned-payload/rejects-embedded-nul",
        test_rejects_embedded_nul);

    return g_test_run ();
}
