#include "wyrebox-daemon-mailbox-select-result.h"

#include <gio/gio.h>
#include <glib.h>

static void
test_mailbox_select_result_copies_fields (void)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) result = { 0 };
    char mailbox_id[] = "mailbox-inbox";
    char mailbox_name[] = "INBOX";
    char mailbox_guid[] = "01890a5d-ac96-7000-8000-000000000001";

    g_assert_true (wyrebox_daemon_mailbox_select_result_init (&result,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
        mailbox_id, mailbox_name, mailbox_guid, 77, 42, 123, &error));
    g_assert_no_error (error);

    mailbox_id[0] = 'X';
    mailbox_name[0] = 'X';
    mailbox_guid[0] = 'X';
    g_assert_cmpstr (result.mailbox_guid, ==,
        "01890a5d-ac96-7000-8000-000000000001");

    g_assert_cmpint (result.kind, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY);
    g_assert_cmpstr (result.mailbox_id, ==, "mailbox-inbox");
    g_assert_cmpstr (result.mailbox_name, ==, "INBOX");
    g_assert_cmpuint (result.uid_validity, ==, 77);
    g_assert_cmpuint (result.uid_next, ==, 42);
    g_assert_cmpuint (result.message_count, ==, 123);
}

static void
test_mailbox_select_result_represents_virtual_mailbox (void)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) result = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_select_result_init (&result,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL,
        "view-project-a", "Projects/Project A", NULL, 99, 1, 12, &error));
    g_assert_no_error (error);

    g_assert_cmpint (result.kind, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL);
    g_assert_cmpstr (result.mailbox_id, ==, "view-project-a");
    g_assert_cmpstr (result.mailbox_name, ==, "Projects/Project A");
    g_assert_cmpuint (result.uid_validity, ==, 99);
    g_assert_cmpuint (result.uid_next, ==, 1);
    g_assert_cmpuint (result.message_count, ==, 12);
}

static void
test_mailbox_select_result_reinitializes (void)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) result = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_select_result_init (&result,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
        "mailbox-inbox", "INBOX", NULL, 77, 42, 5, &error));
    g_assert_no_error (error);

    g_assert_true (wyrebox_daemon_mailbox_select_result_init (&result,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL,
        "view-project-a", "Projects/Project A", NULL, 99, 1, 7, &error));
    g_assert_no_error (error);

    g_assert_cmpint (result.kind, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL);
    g_assert_cmpstr (result.mailbox_id, ==, "view-project-a");
    g_assert_cmpstr (result.mailbox_name, ==, "Projects/Project A");
}

static void
test_mailbox_select_result_rejects_invalid_fields (void)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) result = { 0 };

    g_assert_false (wyrebox_daemon_mailbox_select_result_init (&result,
        (WyreboxDaemonMailboxListEntryKind)99,
        "mailbox-inbox", "INBOX", NULL, 77, 42, 1, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_assert_null (result.mailbox_id);

    g_clear_error (&error);
    g_assert_false (wyrebox_daemon_mailbox_select_result_init (&result,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
        "", "INBOX", NULL, 77, 42, 1, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_assert_null (result.mailbox_id);

    g_clear_error (&error);
    g_assert_false (wyrebox_daemon_mailbox_select_result_init (&result,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
        "mailbox-inbox", "INBOX\n", NULL, 77, 42, 1, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_assert_null (result.mailbox_name);

    g_clear_error (&error);
    g_assert_false (wyrebox_daemon_mailbox_select_result_init (&result,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
        "mailbox-inbox", "INBOX", NULL, 0, 42, 1, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);

    g_clear_error (&error);
    g_assert_false (wyrebox_daemon_mailbox_select_result_init (&result,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
        "mailbox-inbox", "INBOX", NULL, 77, 0, 1, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
}

static void
test_mailbox_select_result_failure_leaves_existing_contents (void)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) result = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_select_result_init (&result,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
        "mailbox-inbox", "INBOX", NULL, 77, 42, 22, &error));
    g_assert_no_error (error);

    g_assert_false (wyrebox_daemon_mailbox_select_result_init (&result,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
        "", "Broken", NULL, 1, 1, 22, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);

    g_assert_cmpint (result.kind, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY);
    g_assert_cmpstr (result.mailbox_id, ==, "mailbox-inbox");
    g_assert_cmpstr (result.mailbox_name, ==, "INBOX");
    g_assert_cmpuint (result.uid_validity, ==, 77);
    g_assert_cmpuint (result.uid_next, ==, 42);
    g_assert_cmpuint (result.message_count, ==, 22);
}

static void
test_mailbox_select_result_allows_zero_message_count (void)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) result = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_select_result_init (&result,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
        "mailbox-inbox", "INBOX", NULL, 77, 42, 0, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (result.message_count, ==, 0);
}

static void
test_mailbox_select_result_guid_is_optional_text (void)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) result = { 0 };

    /* A daemon without mailbox identities sends no GUID: stored as "". */
    g_assert_true (wyrebox_daemon_mailbox_select_result_init (&result,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
        "mailbox-inbox", "INBOX", NULL, 77, 42, 0, &error));
    g_assert_no_error (error);
    g_assert_cmpstr (result.mailbox_guid, ==, "");

    /* Not checked as a UUID here: readers validate what they consume. */
    g_assert_true (wyrebox_daemon_mailbox_select_result_init (&result,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
        "mailbox-inbox", "INBOX", "not-a-uuid", 77, 42, 0, &error));
    g_assert_no_error (error);
    g_assert_cmpstr (result.mailbox_guid, ==, "not-a-uuid");

    g_assert_false (wyrebox_daemon_mailbox_select_result_init (&result,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
        "mailbox-inbox", "INBOX", "guid\xff", 77, 42, 0, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error (&error);
    g_assert_false (wyrebox_daemon_mailbox_select_result_init (&result,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
        "mailbox-inbox", "INBOX", "guid\n", 77, 42, 0, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);

    /* The failures left the previous contents in place. */
    g_assert_cmpstr (result.mailbox_guid, ==, "not-a-uuid");
}

int
main (int argc, char **argv)
{
    g_test_init (&argc, &argv, NULL);

    g_test_add_func ("/daemon-api/mailbox-select-result/copies-fields",
        test_mailbox_select_result_copies_fields);
    g_test_add_func ("/daemon-api/mailbox-select-result/"
        "represents-virtual-mailbox",
        test_mailbox_select_result_represents_virtual_mailbox);
    g_test_add_func ("/daemon-api/mailbox-select-result/reinitializes",
        test_mailbox_select_result_reinitializes);
    g_test_add_func ("/daemon-api/mailbox-select-result/rejects-invalid-fields",
        test_mailbox_select_result_rejects_invalid_fields);
    g_test_add_func ("/daemon-api/mailbox-select-result/"
        "failure-leaves-existing-contents",
        test_mailbox_select_result_failure_leaves_existing_contents);
    g_test_add_func ("/daemon-api/mailbox-select-result/"
        "allows-zero-message-count",
        test_mailbox_select_result_allows_zero_message_count);

    g_test_add_func ("/daemon-api/mailbox-select-result/"
        "guid-is-optional-text",
        test_mailbox_select_result_guid_is_optional_text);

    return g_test_run ();
}
