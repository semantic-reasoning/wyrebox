#include "wyrebox-journal-reader.h"
#include "wyrebox-journal-writer.h"
#include "wyrebox-mailbox-identity-assigned-payload.h"
#include "wyrebox-mailbox-identity-minter.h"

#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>

#define GUID_A "01890a5d-ac96-774b-bcce-b302099a8057"
#define GUID_B "01890a5d-ac96-774b-8cce-b302099a8058"

typedef struct
{
    gchar *root;
    WyreboxJournalWriter *writer;
} Fixture;

typedef struct
{
    gint counter;
    const gchar *fixed;
    gboolean fail;
    gboolean fail_without_error;
    gulong delay_us;
    gboolean destroyed;
} Generator;

static void
remove_tree (const char *path)
{
    g_autoptr (GDir) dir = NULL;
    const char *name = NULL;

    dir = g_dir_open (path, 0, NULL);
    if (dir == NULL) {
        (void)g_remove (path);
        return;
    }

    while ((name = g_dir_read_name (dir)) != NULL) {
        g_autofree char *child = g_build_filename (path, name, NULL);

        remove_tree (child);
    }

    (void)g_rmdir (path);
}

static void
fixture_set_up (Fixture *fixture, gconstpointer user_data)
{
    g_autoptr (GError) error = NULL;

    fixture->root = g_dir_make_tmp ("wyrebox-minter-XXXXXX", &error);
    g_assert_no_error (error);
    fixture->writer = wyrebox_journal_writer_new (fixture->root, &error);
    g_assert_no_error (error);
}

static void
fixture_tear_down (Fixture *fixture, gconstpointer user_data)
{
    g_clear_object (&fixture->writer);
    remove_tree (fixture->root);
    g_clear_pointer (&fixture->root, g_free);
}

static gchar *
generate_guid (gpointer user_data, GError **error)
{
    Generator *generator = user_data;
    gint value = g_atomic_int_add (&generator->counter, 1) + 1;

    /* Widens the window between the registry check and registration. */
    if (generator->delay_us > 0)
        g_usleep (generator->delay_us);
    if (generator->fail_without_error)
        return NULL;
    if (generator->fail) {
        g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
            "no randomness");
        return NULL;
    }
    if (generator->fixed != NULL)
        return g_strdup (generator->fixed);

    return g_strdup_printf ("01890a5d-ac96-7000-8000-%012x", value);
}

static void
mark_destroyed (gpointer user_data)
{
    Generator *generator = user_data;

    generator->destroyed = TRUE;
}

static WyreboxMailboxIdentityMinter *
new_minter (Fixture *fixture, Generator *generator, GError **error)
{
    return wyrebox_mailbox_identity_minter_new (fixture->root,
               fixture->writer, generate_guid, generator, mark_destroyed,
               error);
}

static void
append_identity (Fixture *fixture, const gchar *account_id,
    const gchar *namespace_id, const gchar *guid)
{
    WyreboxMailboxIdentityAssignedPayload payload = {
        .account_id = (char *)account_id,
        .namespace_kind = WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
        .namespace_id = (char *)namespace_id,
        .mailbox_guid = (char *)guid,
    };
    g_autoptr (GBytes) bytes = NULL;
    g_autoptr (GError) error = NULL;
    guint64 offset = 0;
    guint64 sequence = 0;

    bytes = wyrebox_mailbox_identity_assigned_payload_encode (&payload,
            &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_journal_writer_append (fixture->writer,
        WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED, bytes, &offset,
        &sequence, &error));
    g_assert_no_error (error);
}

static guint
count_identity_records (Fixture *fixture)
{
    g_autoptr (WyreboxJournalReader) reader = NULL;
    g_autoptr (GError) error = NULL;
    guint count = 0;

    reader = wyrebox_journal_reader_new (fixture->root, &error);
    g_assert_no_error (error);
    for (;;) {
        g_auto (WyreboxJournalRecord) record = { 0 };
        gboolean eof = FALSE;

        if (!wyrebox_journal_reader_read_next (reader, &record, &eof,
            &error)) {
            g_assert_no_error (error);
            g_assert_true (eof);
            return count;
        }
        if (record.event_type ==
            WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED)
            count++;
    }
}

static void
assert_lookup (WyreboxMailboxIdentityMinter *minter, const gchar *account_id,
    const gchar *namespace_id, const gchar *expected)
{
    g_autofree gchar *guid = NULL;

    g_assert_cmpint (wyrebox_mailbox_identity_minter_lookup (minter,
        account_id, WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, namespace_id,
        &guid), ==, expected != NULL);
    g_assert_cmpstr (guid, ==, expected);
}

static void
test_rebuilds_registry_from_journal (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxMailboxIdentityMinter) minter = NULL;
    g_autoptr (GError) error = NULL;
    g_autofree gchar *guid = NULL;
    Generator generator = { 0 };
    gboolean appended = TRUE;

    append_identity (fixture, "account-1", "inbox:account-1", GUID_A);
    append_identity (fixture, "account-2", "inbox:account-2", GUID_B);

    minter = new_minter (fixture, &generator, &error);
    g_assert_no_error (error);
    assert_lookup (minter, "account-1", "inbox:account-1", GUID_A);
    assert_lookup (minter, "account-2", "inbox:account-2", GUID_B);
    assert_lookup (minter, "account-3", "inbox:account-3", NULL);
    g_assert_false (wyrebox_mailbox_identity_minter_lookup (minter,
        "account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW,
        "inbox:account-1", NULL));

    g_assert_true (wyrebox_mailbox_identity_minter_ensure (minter,
        "account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
        "inbox:account-1", &appended, &guid, &error));
    g_assert_no_error (error);
    g_assert_false (appended);
    g_assert_cmpstr (guid, ==, GUID_A);
    g_assert_cmpint (generator.counter, ==, 0);
    g_assert_cmpuint (count_identity_records (fixture), ==, 2);

    g_clear_object (&minter);
    g_assert_true (generator.destroyed);
}

static void
test_rebuild_keeps_first_record (Fixture *fixture, gconstpointer user_data)
{
    g_autoptr (WyreboxMailboxIdentityMinter) minter = NULL;
    g_autoptr (GError) error = NULL;
    Generator generator = { 0 };

    append_identity (fixture, "account-1", "inbox:account-1", GUID_A);
    append_identity (fixture, "account-1", "inbox:account-1", GUID_B);

    minter = new_minter (fixture, &generator, &error);
    g_assert_no_error (error);
    assert_lookup (minter, "account-1", "inbox:account-1", GUID_A);
}

static void
test_rebuild_fails_on_guid_clash (Fixture *fixture, gconstpointer user_data)
{
    g_autoptr (WyreboxMailboxIdentityMinter) minter = NULL;
    g_autoptr (GError) error = NULL;
    Generator generator = { 0 };

    append_identity (fixture, "account-1", "inbox:account-1", GUID_A);
    append_identity (fixture, "account-2", "inbox:account-2", GUID_A);

    minter = new_minter (fixture, &generator, &error);
    g_assert_null (minter);
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_assert_nonnull (strstr (error->message, GUID_A));
    g_assert_true (generator.destroyed);
}

static void
test_rebuild_fails_on_undecodable_record (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxMailboxIdentityMinter) minter = NULL;
    g_autoptr (GBytes) garbage = g_bytes_new_static ("garbage", 7);
    g_autoptr (GError) error = NULL;
    Generator generator = { 0 };
    guint64 offset = 0;
    guint64 sequence = 0;

    g_assert_true (wyrebox_journal_writer_append (fixture->writer,
        WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED, garbage, &offset,
        &sequence, &error));
    g_assert_no_error (error);

    minter = new_minter (fixture, &generator, &error);
    g_assert_null (minter);
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_assert_nonnull (strstr (error->message, "sequence 1"));
}

typedef struct
{
    WyreboxMailboxIdentityMinter *minter;
    gint *waiting;
    gchar *guid;
    gboolean appended;
} EnsureThread;

static gpointer
ensure_in_thread (gpointer user_data)
{
    EnsureThread *thread = user_data;
    g_autoptr (GError) error = NULL;

    /* Start together once every thread is running. */
    g_atomic_int_dec_and_test (thread->waiting);
    while (g_atomic_int_get (thread->waiting) > 0)
        g_thread_yield ();
    g_assert_true (wyrebox_mailbox_identity_minter_ensure (thread->minter,
        "account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
        "inbox:account-1", &thread->appended, &thread->guid, &error));
    g_assert_no_error (error);

    return NULL;
}

static void
test_concurrent_ensure_appends_one_record (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxMailboxIdentityMinter) minter = NULL;
    g_autoptr (GError) error = NULL;
    Generator generator = { 0 };
    EnsureThread threads[8] = { 0 };
    GThread *handles[G_N_ELEMENTS (threads)] = { 0 };
    gint waiting = G_N_ELEMENTS (threads);
    guint appended = 0;

    generator.delay_us = 20000;
    minter = new_minter (fixture, &generator, &error);
    g_assert_no_error (error);

    for (gsize i = 0; i < G_N_ELEMENTS (threads); i++) {
        threads[i].minter = minter;
        threads[i].waiting = &waiting;
        handles[i] = g_thread_new ("ensure", ensure_in_thread, &threads[i]);
    }

    for (gsize i = 0; i < G_N_ELEMENTS (threads); i++) {
        g_thread_join (handles[i]);
        g_assert_cmpstr (threads[i].guid, ==, threads[0].guid);
        if (threads[i].appended)
            appended++;
    }
    g_assert_cmpuint (appended, ==, 1);
    g_assert_cmpuint (count_identity_records (fixture), ==, 1);
    g_assert_cmpint (generator.counter, ==, 1);
    for (gsize i = 0; i < G_N_ELEMENTS (threads); i++)
        g_free (threads[i].guid);
}

static void
test_two_accounts_get_distinct_guids (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxMailboxIdentityMinter) minter = NULL;
    g_autoptr (WyreboxMailboxIdentityMinter) rebuilt = NULL;
    g_autoptr (GError) error = NULL;
    g_autofree gchar *first = NULL;
    g_autofree gchar *second = NULL;
    Generator generator = { 0 };
    Generator unused = { 0 };

    minter = new_minter (fixture, &generator, &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_mailbox_identity_minter_ensure (minter,
        "account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
        "inbox:account-1", NULL, &first, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_mailbox_identity_minter_ensure (minter,
        "account-2", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
        "inbox:account-2", NULL, &second, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_mailbox_guid_text_is_valid (first));
    g_assert_true (wyrebox_mailbox_guid_text_is_valid (second));
    g_assert_cmpstr (first, !=, second);
    g_assert_cmpuint (count_identity_records (fixture), ==, 2);

    /* A minter rebuilt from the same journal sees both identities. */
    rebuilt = new_minter (fixture, &unused, &error);
    g_assert_no_error (error);
    assert_lookup (rebuilt, "account-1", "inbox:account-1", first);
    assert_lookup (rebuilt, "account-2", "inbox:account-2", second);
}

static gboolean
fail_next_append (const char *journal_root_dir, gpointer user_data,
    GError **error)
{
    gint *remaining = user_data;

    if (*remaining <= 0)
        return TRUE;
    (*remaining)--;
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "disk full");
    return FALSE;
}

static void
test_failed_append_is_busy_and_retryable (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxMailboxIdentityMinter) minter = NULL;
    g_autoptr (GError) error = NULL;
    g_autofree gchar *guid = NULL;
    Generator generator = { 0 };
    gboolean appended = FALSE;
    gint failures = 2;

    minter = new_minter (fixture, &generator, &error);
    g_assert_no_error (error);
    wyrebox_journal_writer_set_test_append_hook (fixture->writer,
        fail_next_append, &failures, NULL);

    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "mailbox identity append for account-1 failed: disk full");
    g_assert_false (wyrebox_mailbox_identity_minter_ensure (minter,
        "account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
        "inbox:account-1", &appended, &guid, &error));
    g_test_assert_expected_messages ();
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_BUSY);
    g_assert_nonnull (strstr (error->message, "disk full"));
    g_assert_false (appended);
    g_assert_null (guid);
    assert_lookup (minter, "account-1", "inbox:account-1", NULL);
    g_assert_cmpuint (count_identity_records (fixture), ==, 0);
    g_clear_error (&error);

    /* A repeated failure is not logged again; warnings are fatal here. */
    g_assert_false (wyrebox_mailbox_identity_minter_ensure (minter,
        "account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
        "inbox:account-1", &appended, &guid, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_BUSY);
    g_clear_error (&error);

    g_assert_true (wyrebox_mailbox_identity_minter_ensure (minter,
        "account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
        "inbox:account-1", &appended, &guid, &error));
    g_assert_no_error (error);
    g_assert_true (appended);
    assert_lookup (minter, "account-1", "inbox:account-1", guid);
    g_assert_cmpuint (count_identity_records (fixture), ==, 1);

    /* A success re-arms the warning. */
    failures = 1;
    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "mailbox identity append for account-2 failed: disk full");
    g_assert_false (wyrebox_mailbox_identity_minter_ensure (minter,
        "account-2", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
        "inbox:account-2", NULL, NULL, &error));
    g_test_assert_expected_messages ();
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_BUSY);
}

static void
test_bad_generator_output_fails (Fixture *fixture, gconstpointer user_data)
{
    g_autoptr (WyreboxMailboxIdentityMinter) minter = NULL;
    g_autoptr (GError) error = NULL;
    Generator generator = { 0 };

    append_identity (fixture, "account-1", "inbox:account-1", GUID_A);
    minter = new_minter (fixture, &generator, &error);
    g_assert_no_error (error);

    generator.fixed = "not-a-guid";
    g_assert_false (wyrebox_mailbox_identity_minter_ensure (minter,
        "account-2", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
        "inbox:account-2", NULL, NULL, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_FAILED);
    g_clear_error (&error);

    generator.fixed = GUID_A;
    g_assert_false (wyrebox_mailbox_identity_minter_ensure (minter,
        "account-2", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
        "inbox:account-2", NULL, NULL, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_FAILED);
    g_clear_error (&error);

    generator.fixed = NULL;
    generator.fail = TRUE;
    g_assert_false (wyrebox_mailbox_identity_minter_ensure (minter,
        "account-2", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
        "inbox:account-2", NULL, NULL, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_BUSY);
    g_assert_nonnull (strstr (error->message, "no randomness"));
    g_clear_error (&error);

    generator.fail = FALSE;
    generator.fail_without_error = TRUE;
    g_assert_false (wyrebox_mailbox_identity_minter_ensure (minter,
        "account-2", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
        "inbox:account-2", NULL, NULL, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_BUSY);

    assert_lookup (minter, "account-2", "inbox:account-2", NULL);
    g_assert_cmpuint (count_identity_records (fixture), ==, 1);
}

static void
test_rejects_invalid_keys (Fixture *fixture, gconstpointer user_data)
{
    g_autoptr (WyreboxMailboxIdentityMinter) minter = NULL;
    g_autoptr (GError) error = NULL;
    Generator generator = { 0 };

    minter = new_minter (fixture, &generator, &error);
    g_assert_no_error (error);

    g_assert_false (wyrebox_mailbox_identity_minter_ensure (minter, "",
        WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, "inbox:", NULL, NULL,
        &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error (&error);
    g_assert_false (wyrebox_mailbox_identity_minter_ensure (minter,
        "account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, "", NULL,
        NULL, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error (&error);
    g_assert_false (wyrebox_mailbox_identity_minter_ensure (minter,
        "account-1", (WyreboxMailboxIdentityNamespaceKind)0,
        "inbox:account-1", NULL, NULL, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error (&error);
    g_assert_false (wyrebox_mailbox_identity_minter_ensure (minter,
        "account-\xff", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
        "inbox:account-1", NULL, NULL, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error (&error);
    g_assert_false (wyrebox_mailbox_identity_minter_ensure (minter,
        "account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
        "inbox:\xc3", NULL, NULL, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);

    g_assert_cmpint (generator.counter, ==, 0);
    g_assert_cmpuint (count_identity_records (fixture), ==, 0);
}

static void
test_keys_do_not_collide (Fixture *fixture, gconstpointer user_data)
{
    g_autoptr (WyreboxMailboxIdentityMinter) minter = NULL;
    g_autoptr (GError) error = NULL;
    Generator generator = { 0 };
    gboolean appended = FALSE;

    minter = new_minter (fixture, &generator, &error);
    g_assert_no_error (error);

    /* "a" + "bc" and "ab" + "c" are different keys. */
    g_assert_true (wyrebox_mailbox_identity_minter_ensure (minter, "a",
        WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, "bc", &appended, NULL,
        &error));
    g_assert_no_error (error);
    g_assert_true (appended);
    g_assert_true (wyrebox_mailbox_identity_minter_ensure (minter, "ab",
        WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, "c", &appended, NULL,
        &error));
    g_assert_no_error (error);
    g_assert_true (appended);
    g_assert_cmpuint (count_identity_records (fixture), ==, 2);
}

#define ADD_MINTER_TEST(path, func) \
        g_test_add ("/daemon/mailbox-identity-minter/" path, Fixture, NULL, \
            fixture_set_up, func, fixture_tear_down)

int
main (int argc, char **argv)
{
    g_test_init (&argc, &argv, NULL);

    ADD_MINTER_TEST ("rebuilds-registry-from-journal",
        test_rebuilds_registry_from_journal);
    ADD_MINTER_TEST ("rebuild-keeps-first-record",
        test_rebuild_keeps_first_record);
    ADD_MINTER_TEST ("rebuild-fails-on-guid-clash",
        test_rebuild_fails_on_guid_clash);
    ADD_MINTER_TEST ("rebuild-fails-on-undecodable-record",
        test_rebuild_fails_on_undecodable_record);
    ADD_MINTER_TEST ("concurrent-ensure-appends-one-record",
        test_concurrent_ensure_appends_one_record);
    ADD_MINTER_TEST ("two-accounts-get-distinct-guids",
        test_two_accounts_get_distinct_guids);
    ADD_MINTER_TEST ("failed-append-is-busy-and-retryable",
        test_failed_append_is_busy_and_retryable);
    ADD_MINTER_TEST ("bad-generator-output-fails",
        test_bad_generator_output_fails);
    ADD_MINTER_TEST ("rejects-invalid-keys", test_rejects_invalid_keys);
    ADD_MINTER_TEST ("keys-do-not-collide", test_keys_do_not_collide);

    return g_test_run ();
}
