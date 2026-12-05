/*
 * Old/new reader compatibility of mailboxGuid @7 (ADR 0008 item 11, #367).
 * daemon-api-v0.capnp is a frozen copy of the schema before the field was
 * added; Cap'n Proto structs are matched by layout, so a message built with
 * one schema can be read through the other.
 */
#include "wyrebox-daemon-capnp-codec.h"
#include "wyrebox-daemon-mailbox-list-result.h"
#include "wyrebox-daemon-mailbox-select-result.h"
#include "wyrebox-daemon-response-frame.h"

#include <capnp/message.h>
#include <capnp/serialize.h>

#include <glib.h>

#include "daemon-api-v0.capnp.h"
#include "wyrebox-daemon-api.capnp.h"

#define INBOX_GUID "01890a5d-ac96-7000-8000-000000000001"
#define VIEW_GUID "01890a5d-ac96-7000-8000-000000000002"

static GBytes *
encode_new_list_response (void)
{
    g_auto (WyreboxDaemonMailboxListResult) list = { };
    g_auto (WyreboxDaemonResponseFrame) frame = { };
    g_autoptr (GError) error = NULL;
    GBytes *bytes = NULL;

    wyrebox_daemon_mailbox_list_result_init_empty (&list);
    g_assert_true (wyrebox_daemon_mailbox_list_result_append_entry (&list,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY, "mailbox-inbox", "INBOX",
        INBOX_GUID, "/", "\\Inbox", TRUE,
        WYREBOX_DAEMON_MAILBOX_LIST_CHILD_STATE_HAS_NO_CHILDREN, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_mailbox_list_result_append_entry (&list,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL, "view-projects", "Projects",
        VIEW_GUID, "/", NULL, FALSE,
        WYREBOX_DAEMON_MAILBOX_LIST_CHILD_STATE_HAS_CHILDREN, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_response_frame_init_mailbox_list (&frame,
        "request-list", "corr-list", &list, &error));
    g_assert_no_error (error);

    bytes = wyrebox_daemon_capnp_codec_encode_response_frame (&frame, NULL,
            &error);
    g_assert_no_error (error);
    g_assert_nonnull (bytes);
    return bytes;
}

static GBytes *
encode_new_select_response (void)
{
    g_auto (WyreboxDaemonMailboxSelectResult) select = { };
    g_auto (WyreboxDaemonResponseFrame) frame = { };
    g_autoptr (GError) error = NULL;
    GBytes *bytes = NULL;

    g_assert_true (wyrebox_daemon_mailbox_select_result_init (&select,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL, "view-projects", "Projects",
        VIEW_GUID, 77, 42, 7, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_response_frame_init_mailbox_select (&frame,
        "request-select", "corr-select", &select, &error));
    g_assert_no_error (error);

    bytes = wyrebox_daemon_capnp_codec_encode_response_frame (&frame, NULL,
            &error);
    g_assert_no_error (error);
    g_assert_nonnull (bytes);
    return bytes;
}

static kj::ArrayPtr < const capnp::word >
bytes_as_words (GBytes *bytes)
{
    gsize size = 0;
    gconstpointer data = g_bytes_get_data (bytes, &size);

    g_assert_cmpuint (size % sizeof (capnp::word), ==, 0);
    return kj::ArrayPtr < const capnp::word > (
        static_cast < const capnp::word *> (data), size / sizeof (capnp::word));
}

static GBytes *
flatten (capnp::MallocMessageBuilder &builder)
{
    auto words = capnp::messageToFlatArray (builder);
    auto bytes = words.asBytes ();

    return g_bytes_new (bytes.begin (), bytes.size ());
}

/* A reader built before mailboxGuid sees every older field unchanged. */
static void
test_old_reader_ignores_list_guid (void)
{
    g_autoptr (GBytes) bytes = encode_new_list_response ();
    capnp::FlatArrayMessageReader reader (bytes_as_words (bytes));
    auto frame = reader.getRoot < wyrebox_v0::ResponseFrame > ();

    g_assert_true (frame.isMailboxList ());
    g_assert_cmpstr (frame.getRequestId ().cStr (), ==, "request-list");
    g_assert_cmpstr (frame.getCorrelationId ().cStr (), ==, "corr-list");

    auto list = frame.getMailboxList ();
    g_assert_cmpstr (list.getRequestId ().cStr (), ==, "request-list");
    auto entries = list.getEntries ();
    g_assert_cmpuint (entries.size (), ==, 2);

    auto inbox = entries[0];
    g_assert_true (inbox.getKind () ==
        wyrebox_v0::MailboxListEntryKind::ORDINARY);
    g_assert_cmpstr (inbox.getMailboxId ().cStr (), ==, "mailbox-inbox");
    g_assert_cmpstr (inbox.getMailboxName ().cStr (), ==, "INBOX");
    g_assert_cmpstr (inbox.getHierarchyDelimiter ().cStr (), ==, "/");
    g_assert_cmpstr (inbox.getSpecialUse ().cStr (), ==, "\\Inbox");
    g_assert_true (inbox.getSelectable ());
    g_assert_true (inbox.getChildState () ==
        wyrebox_v0::MailboxListChildState::HAS_NO_CHILDREN);

    auto view = entries[1];
    g_assert_true (view.getKind () ==
        wyrebox_v0::MailboxListEntryKind::VIRTUAL);
    g_assert_cmpstr (view.getMailboxId ().cStr (), ==, "view-projects");
    g_assert_cmpstr (view.getMailboxName ().cStr (), ==, "Projects");
    g_assert_cmpstr (view.getHierarchyDelimiter ().cStr (), ==, "/");
    g_assert_cmpstr (view.getSpecialUse ().cStr (), ==, "");
    g_assert_false (view.getSelectable ());
    g_assert_true (view.getChildState () ==
        wyrebox_v0::MailboxListChildState::HAS_CHILDREN);
}

static void
test_old_reader_ignores_select_guid (void)
{
    g_autoptr (GBytes) bytes = encode_new_select_response ();
    capnp::FlatArrayMessageReader reader (bytes_as_words (bytes));
    auto frame = reader.getRoot < wyrebox_v0::ResponseFrame > ();

    g_assert_true (frame.isMailboxSelect ());
    g_assert_cmpstr (frame.getRequestId ().cStr (), ==, "request-select");

    auto select = frame.getMailboxSelect ();
    g_assert_cmpstr (select.getRequestId ().cStr (), ==, "request-select");
    g_assert_true (select.getKind () ==
        wyrebox_v0::MailboxListEntryKind::VIRTUAL);
    g_assert_cmpstr (select.getMailboxId ().cStr (), ==, "view-projects");
    g_assert_cmpstr (select.getMailboxName ().cStr (), ==, "Projects");
    g_assert_cmpuint (select.getUidValidity (), ==, 77);
    g_assert_cmpuint (select.getUidNext (), ==, 42);
    g_assert_cmpuint (select.getMessageCount (), ==, 7);
}

/* The new schema reads the GUID back from the production encoding. */
static void
test_new_reader_sees_guid_in_new_layout (void)
{
    g_autoptr (GBytes) list_bytes = encode_new_list_response ();
    g_autoptr (GBytes) select_bytes = encode_new_select_response ();
    capnp::FlatArrayMessageReader list_reader (bytes_as_words (list_bytes));
    capnp::FlatArrayMessageReader select_reader (bytes_as_words (
            select_bytes));
    auto entries = list_reader.getRoot < ResponseFrame > ().getMailboxList ()
        .getEntries ();
    auto select = select_reader.getRoot < ResponseFrame >
        ().getMailboxSelect ();

    g_assert_cmpstr (entries[0].getMailboxGuid ().cStr (), ==, INBOX_GUID);
    g_assert_cmpstr (entries[1].getMailboxGuid ().cStr (), ==, VIEW_GUID);
    g_assert_cmpstr (select.getMailboxGuid ().cStr (), ==, VIEW_GUID);
}

/* A daemon built before mailboxGuid: the new decoder reads an empty GUID. */
static void
test_new_reader_decodes_old_list_with_empty_guid (void)
{
    capnp::MallocMessageBuilder builder;
    auto frame = builder.initRoot < wyrebox_v0::ResponseFrame > ();
    g_auto (WyreboxDaemonResponseFrame) decoded = { };
    g_autoptr (GBytes) bytes = NULL;
    g_autoptr (GError) error = NULL;
    const WyreboxDaemonMailboxListEntry *entry = NULL;

    frame.setRequestId ("request-old-list");
    auto list = frame.initMailboxList ();
    list.setRequestId ("request-old-list");
    auto entries = list.initEntries (1);
    entries[0].setKind (wyrebox_v0::MailboxListEntryKind::ORDINARY);
    entries[0].setMailboxId ("mailbox-inbox");
    entries[0].setMailboxName ("INBOX");
    entries[0].setHierarchyDelimiter ("/");
    entries[0].setSpecialUse ("\\Inbox");
    entries[0].setSelectable (true);
    entries[0].setChildState (
        wyrebox_v0::MailboxListChildState::HAS_NO_CHILDREN);
    bytes = flatten (builder);

    g_assert_true (wyrebox_daemon_capnp_codec_decode_response_frame (bytes,
        &decoded, &error));
    g_assert_no_error (error);
    g_assert_cmpint (decoded.kind, ==,
        WYREBOX_DAEMON_RESPONSE_FRAME_MAILBOX_LIST);
    g_assert_cmpuint (wyrebox_daemon_mailbox_list_result_get_n_entries
            (&decoded.mailbox_list), ==, 1);
    entry = wyrebox_daemon_mailbox_list_result_get_entry
            (&decoded.mailbox_list, 0);
    g_assert_cmpstr (entry->mailbox_id, ==, "mailbox-inbox");
    g_assert_cmpstr (entry->mailbox_name, ==, "INBOX");
    g_assert_cmpstr (entry->mailbox_guid, ==, "");
    g_assert_cmpstr (entry->hierarchy_delimiter, ==, "/");
    g_assert_cmpstr (entry->special_use, ==, "\\Inbox");
    g_assert_true (entry->is_selectable);
    g_assert_cmpint (entry->child_state, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_CHILD_STATE_HAS_NO_CHILDREN);
}

static void
test_new_reader_decodes_old_select_with_empty_guid (void)
{
    capnp::MallocMessageBuilder builder;
    auto frame = builder.initRoot < wyrebox_v0::ResponseFrame > ();
    g_auto (WyreboxDaemonResponseFrame) decoded = { };
    g_autoptr (GBytes) bytes = NULL;
    g_autoptr (GError) error = NULL;

    frame.setRequestId ("request-old-select");
    auto select = frame.initMailboxSelect ();
    select.setRequestId ("request-old-select");
    select.setKind (wyrebox_v0::MailboxListEntryKind::ORDINARY);
    select.setMailboxId ("mailbox-inbox");
    select.setMailboxName ("INBOX");
    select.setUidValidity (77);
    select.setUidNext (42);
    select.setMessageCount (7);
    bytes = flatten (builder);

    g_assert_true (wyrebox_daemon_capnp_codec_decode_response_frame (bytes,
        &decoded, &error));
    g_assert_no_error (error);
    g_assert_cmpint (decoded.kind, ==,
        WYREBOX_DAEMON_RESPONSE_FRAME_MAILBOX_SELECT);
    g_assert_cmpstr (decoded.mailbox_select.mailbox_id, ==, "mailbox-inbox");
    g_assert_cmpstr (decoded.mailbox_select.mailbox_name, ==, "INBOX");
    g_assert_cmpstr (decoded.mailbox_select.mailbox_guid, ==, "");
    g_assert_cmpuint (decoded.mailbox_select.uid_validity, ==, 77);
    g_assert_cmpuint (decoded.mailbox_select.uid_next, ==, 42);
    g_assert_cmpuint (decoded.mailbox_select.message_count, ==, 7);
}

int
main (int argc, char **argv)
{
    g_test_init (&argc, &argv, NULL);

    g_test_add_func ("/daemon-api/capnp-compat/old-reader-ignores-list-guid",
        test_old_reader_ignores_list_guid);
    g_test_add_func ("/daemon-api/capnp-compat/old-reader-ignores-select-guid",
        test_old_reader_ignores_select_guid);
    g_test_add_func ("/daemon-api/capnp-compat/"
        "new-reader-sees-guid-in-new-layout",
        test_new_reader_sees_guid_in_new_layout);
    g_test_add_func ("/daemon-api/capnp-compat/"
        "new-reader-decodes-old-list-with-empty-guid",
        test_new_reader_decodes_old_list_with_empty_guid);
    g_test_add_func ("/daemon-api/capnp-compat/"
        "new-reader-decodes-old-select-with-empty-guid",
        test_new_reader_decodes_old_select_with_empty_guid);

    return g_test_run ();
}
