#include "wyrebox-mailbox-guid-text.h"

#include <glib.h>

/*
 * The canonical GUID text rule lives in the daemon-client library so the
 * Dovecot plugin and the journal share it (ADR 0008). This test links only
 * the client library.
 */

static void
test_accepts_canonical_v7 (void)
{
    g_assert_true (wyrebox_mailbox_guid_text_is_valid (
            "01890a5d-ac96-774b-bcce-b302099a8057"));
    g_assert_true (wyrebox_mailbox_guid_text_is_valid (
            "01890a5d-ac96-774b-8cce-b302099a8057"));
    g_assert_true (wyrebox_mailbox_guid_text_is_valid (
            "01890a5d-ac96-774b-9cce-b302099a8057"));
    g_assert_true (wyrebox_mailbox_guid_text_is_valid (
            "01890a5d-ac96-774b-acce-b302099a8057"));
}

static void
test_rejects_non_canonical_spellings (void)
{
    g_assert_false (wyrebox_mailbox_guid_text_is_valid (NULL));
    g_assert_false (wyrebox_mailbox_guid_text_is_valid (""));
    g_assert_false (wyrebox_mailbox_guid_text_is_valid (
            "01890A5D-AC96-774B-BCCE-B302099A8057"));
    g_assert_false (wyrebox_mailbox_guid_text_is_valid (
            "01890a5d-ac96-774b-bcce-b302099a805F"));
    g_assert_false (wyrebox_mailbox_guid_text_is_valid (
            "{01890a5d-ac96-774b-bcce-b302099a8057}"));
    g_assert_false (wyrebox_mailbox_guid_text_is_valid (
            "01890a5dac96774bbcceb302099a8057"));
    g_assert_false (wyrebox_mailbox_guid_text_is_valid (
            "01890a5d-ac96-774b-bcce-b302099a805"));
    g_assert_false (wyrebox_mailbox_guid_text_is_valid (
            "01890a5d-ac96-774b-bcce-b302099a80570"));
    g_assert_false (wyrebox_mailbox_guid_text_is_valid (
            "01890a5d_ac96-774b-bcce-b302099a8057"));
}

static void
test_rejects_wrong_version_and_variant (void)
{
    g_assert_false (wyrebox_mailbox_guid_text_is_valid (
            "01890a5d-ac96-474b-bcce-b302099a8057"));
    g_assert_false (wyrebox_mailbox_guid_text_is_valid (
            "01890a5d-ac96-774b-7cce-b302099a8057"));
    g_assert_false (wyrebox_mailbox_guid_text_is_valid (
            "01890a5d-ac96-774b-ccce-b302099a8057"));
    g_assert_false (wyrebox_mailbox_guid_text_is_valid (
            "00000000-0000-0000-0000-000000000000"));
    g_assert_false (wyrebox_mailbox_guid_text_is_valid (
            "ffffffff-ffff-ffff-ffff-ffffffffffff"));
}

int
main (int argc, char **argv)
{
    g_test_init (&argc, &argv, NULL);
    g_test_add_func ("/mailbox-guid-text/accepts-canonical-v7",
        test_accepts_canonical_v7);
    g_test_add_func ("/mailbox-guid-text/rejects-non-canonical-spellings",
        test_rejects_non_canonical_spellings);
    g_test_add_func ("/mailbox-guid-text/rejects-wrong-version-and-variant",
        test_rejects_wrong_version_and_variant);
    return g_test_run ();
}
