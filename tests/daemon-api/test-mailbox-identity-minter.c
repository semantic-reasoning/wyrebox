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
append_identity_at (Fixture *fixture, const gchar *account_id,
    WyreboxMailboxIdentityNamespaceKind namespace_kind,
    const gchar *namespace_id, const gchar *guid, guint64 *out_offset,
    guint64 *out_sequence)
{
    WyreboxMailboxIdentityAssignedPayload payload = {
        .account_id = (char *)account_id,
        .namespace_kind = namespace_kind,
        .namespace_id = (char *)namespace_id,
        .mailbox_guid = (char *)guid,
    };
    g_autoptr (GBytes) bytes = NULL;
    g_autoptr (GError) error = NULL;

    bytes = wyrebox_mailbox_identity_assigned_payload_encode (&payload,
            &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_journal_writer_append (fixture->writer,
        WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED, bytes, out_offset,
        out_sequence, &error));
    g_assert_no_error (error);
}

static void
append_identity (Fixture *fixture, const gchar *account_id,
    const gchar *namespace_id, const gchar *guid)
{
    guint64 offset = 0;
    guint64 sequence = 0;

    append_identity_at (fixture, account_id,
        WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, namespace_id, guid,
        &offset, &sequence);
}

/* Finds the position of the first identity record of the given key. */
static void
find_identity_record (Fixture *fixture, const gchar *account_id,
    const gchar *namespace_id, guint64 *out_offset, guint64 *out_sequence)
{
    g_autoptr (WyreboxJournalReader) reader = NULL;
    g_autoptr (GError) error = NULL;

    *out_offset = 0;
    *out_sequence = 0;
    reader = wyrebox_journal_reader_new (fixture->root, &error);
    g_assert_no_error (error);
    for (;;) {
        g_auto (WyreboxJournalRecord) record = { 0 };
        g_auto (WyreboxMailboxIdentityAssignedPayload) payload = { 0 };
        gboolean eof = FALSE;

        if (!wyrebox_journal_reader_read_next (reader, &record, &eof,
            &error)) {
            g_assert_no_error (error);
            g_assert_true (eof);
            return;
        }
        if (record.event_type !=
            WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED)
            continue;
        g_assert_true (wyrebox_mailbox_identity_assigned_payload_decode (
                record.payload, &payload, &error));
        g_assert_no_error (error);
        if (g_strcmp0 (payload.account_id, account_id) == 0 &&
            g_strcmp0 (payload.namespace_id, namespace_id) == 0) {
            *out_offset = record.offset;
            *out_sequence = record.sequence;
            return;
        }
    }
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

static void
record_observed (const WyreboxJournalRecord *record, gpointer user_data)
{
    GPtrArray *observed = user_data;

    g_ptr_array_add (observed, g_strdup_printf ("%" G_GUINT64_FORMAT ":%u",
        record->sequence, (guint)record->event_type));
}

static void
test_rebuild_reports_records_to_observer (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxMailboxIdentityMinter) minter = NULL;
    g_autoptr (GPtrArray) observed = g_ptr_array_new_with_free_func (g_free);
    g_autoptr (GBytes) opaque = g_bytes_new_static ("opaque", 6);
    g_autoptr (GError) error = NULL;
    g_autofree gchar *expected_1 = NULL;
    g_autofree gchar *expected_2 = NULL;
    g_autofree gchar *expected_3 = NULL;
    Generator generator = { 0 };
    guint64 offset = 0;
    guint64 sequence = 0;
    guint64 durable_end = 0;
    gboolean appended = FALSE;

    append_identity (fixture, "account-1", "inbox:account-1", GUID_A);
    /* The rebuild must report records it does not decode, too. */
    g_assert_true (wyrebox_journal_writer_append (fixture->writer,
        WYREBOX_JOURNAL_EVENT_MESSAGE_APPENDED, opaque, &offset, &sequence,
        &error));
    g_assert_no_error (error);
    append_identity (fixture, "account-2", "inbox:account-2", GUID_B);
    durable_end = wyrebox_journal_writer_get_durable_end (fixture->writer);

    minter = wyrebox_mailbox_identity_minter_new_with_observer (fixture->root,
            fixture->writer, generate_guid, &generator, mark_destroyed,
            record_observed, observed, &error);
    g_assert_no_error (error);

    expected_1 = g_strdup_printf ("1:%u",
            (guint)WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED);
    expected_2 = g_strdup_printf ("2:%u",
            (guint)WYREBOX_JOURNAL_EVENT_MESSAGE_APPENDED);
    expected_3 = g_strdup_printf ("3:%u",
            (guint)WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED);
    g_assert_cmpuint (observed->len, ==, 3);
    g_assert_cmpstr (g_ptr_array_index (observed, 0), ==, expected_1);
    g_assert_cmpstr (g_ptr_array_index (observed, 1), ==, expected_2);
    g_assert_cmpstr (g_ptr_array_index (observed, 2), ==, expected_3);
    g_assert_cmpuint (wyrebox_mailbox_identity_minter_get_rebuild_end (
            minter), ==, durable_end);
    assert_lookup (minter, "account-2", "inbox:account-2", GUID_B);

    /* Minting later appends records the observer no longer sees. */
    g_assert_true (wyrebox_mailbox_identity_minter_ensure (minter,
        "account-3", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
        "inbox:account-3", &appended, NULL, &error));
    g_assert_no_error (error);
    g_assert_true (appended);
    g_assert_cmpuint (observed->len, ==, 3);
    g_assert_cmpuint (wyrebox_mailbox_identity_minter_get_rebuild_end (
            minter), ==, durable_end);
    g_assert_cmpuint (wyrebox_journal_writer_get_durable_end (
            fixture->writer), >, durable_end);
}

static void
test_rebuild_end_of_empty_journal (Fixture *fixture, gconstpointer user_data)
{
    g_autoptr (WyreboxMailboxIdentityMinter) minter = NULL;
    g_autoptr (GError) error = NULL;
    Generator generator = { 0 };

    minter = wyrebox_mailbox_identity_minter_new_with_observer (fixture->root,
            fixture->writer, generate_guid, &generator, mark_destroyed,
            NULL, NULL, &error);
    g_assert_no_error (error);
    g_assert_cmpuint (wyrebox_mailbox_identity_minter_get_rebuild_end (
            minter), ==, 0);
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

static void
test_ensure_record_reports_position (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxMailboxIdentityMinter) minter = NULL;
    g_autoptr (GError) error = NULL;
    g_autofree gchar *guid = NULL;
    g_autofree gchar *again_guid = NULL;
    Generator generator = { 0 };
    gboolean appended = FALSE;
    guint64 offset = 0;
    guint64 sequence = 0;
    guint64 again_offset = 0;
    guint64 again_sequence = 0;
    guint64 record_offset = 0;
    guint64 record_sequence = 0;

    /* An earlier record puts the new one at a nonzero offset. */
    append_identity (fixture, "account-1", "inbox:account-1", GUID_A);
    minter = new_minter (fixture, &generator, &error);
    g_assert_no_error (error);

    g_assert_true (wyrebox_mailbox_identity_minter_ensure_record (minter,
        "account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW,
        "view-1", &appended, &guid, &offset, &sequence, &error));
    g_assert_no_error (error);
    g_assert_true (appended);
    find_identity_record (fixture, "account-1", "view-1", &record_offset,
        &record_sequence);
    g_assert_cmpuint (record_offset, >, 0);
    g_assert_cmpuint (offset, ==, record_offset);
    g_assert_cmpuint (sequence, ==, record_sequence);
    g_assert_cmpuint (sequence, ==, 2);

    g_assert_true (wyrebox_mailbox_identity_minter_ensure_record (minter,
        "account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW,
        "view-1", &appended, &again_guid, &again_offset, &again_sequence,
        &error));
    g_assert_no_error (error);
    g_assert_false (appended);
    g_assert_cmpstr (again_guid, ==, guid);
    g_assert_cmpuint (again_offset, ==, offset);
    g_assert_cmpuint (again_sequence, ==, sequence);
    g_assert_cmpuint (count_identity_records (fixture), ==, 2);
}

static void
test_ensure_record_after_rebuild (Fixture *fixture, gconstpointer user_data)
{
    g_autoptr (WyreboxMailboxIdentityMinter) minter = NULL;
    g_autoptr (GError) error = NULL;
    g_autofree gchar *guid = NULL;
    Generator generator = { 0 };
    gboolean appended = TRUE;
    guint64 first_offset = 0;
    guint64 first_sequence = 0;
    guint64 second_offset = 0;
    guint64 second_sequence = 0;
    guint64 offset = 0;
    guint64 sequence = 0;

    append_identity (fixture, "account-1", "inbox:account-1",
        "01890a5d-ac96-774b-8cce-b302099a8059");
    append_identity_at (fixture, "account-1",
        WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW, "view-1", GUID_A,
        &first_offset, &first_sequence);
    /* A later record of the same key loses, as in catch-up replay. */
    append_identity_at (fixture, "account-1",
        WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW, "view-1", GUID_B,
        &second_offset, &second_sequence);
    g_assert_cmpuint (first_offset, >, 0);
    g_assert_cmpuint (second_offset, >, first_offset);

    minter = new_minter (fixture, &generator, &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_mailbox_identity_minter_ensure_record (minter,
        "account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW,
        "view-1", &appended, &guid, &offset, &sequence, &error));
    g_assert_no_error (error);
    g_assert_false (appended);
    g_assert_cmpstr (guid, ==, GUID_A);
    g_assert_cmpuint (offset, ==, first_offset);
    g_assert_cmpuint (sequence, ==, first_sequence);
    g_assert_cmpuint (sequence, ==, 2);
    g_assert_cmpint (generator.counter, ==, 0);
}

static void
test_failed_ensure_record_reports_nothing (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxMailboxIdentityMinter) minter = NULL;
    g_autoptr (GError) error = NULL;
    gchar *guid = (gchar *)"stale";
    Generator generator = { .fail = TRUE };
    gboolean appended = TRUE;
    guint64 offset = 7;
    guint64 sequence = 7;

    minter = new_minter (fixture, &generator, &error);
    g_assert_no_error (error);
    g_assert_false (wyrebox_mailbox_identity_minter_ensure_record (minter,
        "account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW,
        "view-1", &appended, &guid, &offset, &sequence, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_BUSY);
    g_assert_false (appended);
    g_assert_null (guid);
    g_assert_cmpuint (offset, ==, 0);
    g_assert_cmpuint (sequence, ==, 0);
}

static void
test_failed_append_then_retry_reports_position (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxMailboxIdentityMinter) minter = NULL;
    g_autoptr (GError) error = NULL;
    g_autofree gchar *retry_guid = NULL;
    gchar *guid = (gchar *)"stale";
    Generator generator = { 0 };
    gint failures = 1;
    gboolean appended = TRUE;
    guint64 offset = 7;
    guint64 sequence = 7;
    guint64 record_offset = 0;
    guint64 record_sequence = 0;

    append_identity (fixture, "account-1", "inbox:account-1", GUID_A);
    minter = new_minter (fixture, &generator, &error);
    g_assert_no_error (error);
    wyrebox_journal_writer_set_test_append_hook (fixture->writer,
        fail_next_append, &failures, NULL);

    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "mailbox identity append for account-1 failed: disk full");
    g_assert_false (wyrebox_mailbox_identity_minter_ensure_record (minter,
        "account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW,
        "view-1", &appended, &guid, &offset, &sequence, &error));
    g_test_assert_expected_messages ();
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_BUSY);
    g_assert_false (appended);
    g_assert_null (guid);
    g_assert_cmpuint (offset, ==, 0);
    g_assert_cmpuint (sequence, ==, 0);
    g_clear_error (&error);

    g_assert_true (wyrebox_mailbox_identity_minter_ensure_record (minter,
        "account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW,
        "view-1", &appended, &retry_guid, &offset, &sequence, &error));
    g_assert_no_error (error);
    g_assert_true (appended);
    find_identity_record (fixture, "account-1", "view-1", &record_offset,
        &record_sequence);
    g_assert_cmpuint (offset, ==, record_offset);
    g_assert_cmpuint (sequence, ==, record_sequence);
    g_assert_cmpuint (sequence, ==, 2);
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
    ADD_MINTER_TEST ("rebuild-reports-records-to-observer",
        test_rebuild_reports_records_to_observer);
    ADD_MINTER_TEST ("rebuild-end-of-empty-journal",
        test_rebuild_end_of_empty_journal);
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
    ADD_MINTER_TEST ("ensure-record-reports-position",
        test_ensure_record_reports_position);
    ADD_MINTER_TEST ("ensure-record-after-rebuild",
        test_ensure_record_after_rebuild);
    ADD_MINTER_TEST ("failed-ensure-record-reports-nothing",
        test_failed_ensure_record_reports_nothing);
    ADD_MINTER_TEST ("failed-append-then-retry-reports-position",
        test_failed_append_then_retry_reports_position);

    return g_test_run ();
}
