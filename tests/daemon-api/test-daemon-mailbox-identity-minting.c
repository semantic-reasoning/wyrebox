#include "wyrebox-daemon-delivery-ingestion-dispatcher.h"
#include "wyrebox-daemon-delivery-materialization.h"
#include "wyrebox-daemon-mailbox-identity-adoption.h"
#include "wyrebox-daemon-runtime.h"
#include "wyrebox-derived-view-materializer.h"
#include "wyrebox-duckdb-shared.h"
#include "wyrebox-eml-ingestor.h"
#include "wyrebox-journal-reader.h"
#include "wyrebox-journal-writer.h"
#include "wyrebox-local-object-store.h"
#include "wyrebox-mailbox-identity-assigned-payload.h"
#include "wyrebox-mailbox-identity-minter.h"
#include "wyrebox-message-appended-payload.h"
#include "wyrebox-postfix-lmtp-reply.h"
#include "wyrebox-postfix-pipe-outcome.h"

#include <duckdb.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sysexits.h>
#include <unistd.h>

#define JOURNAL_SEGMENT_NAME "00000000000000000000.wbj"

typedef struct
{
    gchar *root;
    gchar *object_root;
    gchar *journal_root;
    gchar *catalog_path;
    gint guid_counter;
    WyreboxLocalObjectStore *object_store;
    WyreboxJournalWriter *writer;
    WyreboxDaemonDeliveryMaterialization *materialization;
    WyreboxMailboxIdentityMinter *minter;
    /* Journal keys the minter's rebuild reported, for adopt(). */
    WyreboxDaemonMailboxIdentityAdoptionScan *scan;
    /* adopt() reads the whole journal instead of using @scan. */
    gboolean whole_journal;
    WyreboxEmlIngestor *ingestor;
    GBytes *message;
} Fixture;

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

static gchar *
generate_guid (gpointer user_data, GError **error)
{
    gint *counter = user_data;
    gint value = g_atomic_int_add (counter, 1) + 1;

    return g_strdup_printf ("01890a5d-ac96-7000-8000-%012x", value);
}

/* Opens the writer and everything that depends on it. */
static void
fixture_open (Fixture *fixture)
{
    g_autoptr (GError) error = NULL;

    fixture->writer = wyrebox_journal_writer_new (fixture->journal_root,
            &error);
    g_assert_no_error (error);
    fixture->materialization = wyrebox_daemon_delivery_materialization_new (
        fixture->catalog_path, fixture->journal_root, fixture->writer,
        fixture->object_store, &error);
    g_assert_no_error (error);
    fixture->scan = wyrebox_daemon_mailbox_identity_adoption_scan_new ();
    fixture->minter = wyrebox_mailbox_identity_minter_new_with_observer (
        fixture->journal_root, fixture->writer, generate_guid,
        &fixture->guid_counter, NULL,
        wyrebox_daemon_mailbox_identity_adoption_scan_observe, fixture->scan,
        &error);
    g_assert_no_error (error);
    fixture->ingestor = wyrebox_eml_ingestor_new_with_journal (
        fixture->object_store, fixture->writer);
    wyrebox_daemon_mailbox_identity_install_delivery_minting (
        fixture->ingestor, fixture->minter, fixture->materialization);
}

/* Drops every reference to the writer, like a daemon exit. */
static void
fixture_close (Fixture *fixture)
{
    g_clear_object (&fixture->ingestor);
    g_clear_object (&fixture->minter);
    g_clear_pointer (&fixture->scan,
        wyrebox_daemon_mailbox_identity_adoption_scan_free);
    if (fixture->materialization != NULL)
        wyrebox_daemon_delivery_materialization_stop (
            fixture->materialization);
    g_clear_object (&fixture->materialization);
    g_clear_object (&fixture->writer);
}

static void
fixture_set_up (Fixture *fixture, gconstpointer user_data)
{
    const char *fixture_dir = g_getenv ("WYREBOX_EML_FIXTURE_DIR");
    g_autoptr (GError) error = NULL;
    g_autofree gchar *path = NULL;
    g_autofree gchar *contents = NULL;
    gsize length = 0;

    g_assert_nonnull (fixture_dir);
    path = g_build_filename (fixture_dir, "simple-crlf.eml", NULL);
    g_assert_true (g_file_get_contents (path, &contents, &length, &error));
    g_assert_no_error (error);
    fixture->message = g_bytes_new_take (g_steal_pointer (&contents), length);

    fixture->root = g_dir_make_tmp ("wyrebox-identity-minting-XXXXXX",
            &error);
    g_assert_no_error (error);
    fixture->object_root = g_build_filename (fixture->root, "objects", NULL);
    fixture->journal_root = g_build_filename (fixture->root, "journal", NULL);
    fixture->catalog_path = g_build_filename (fixture->root,
            "catalog.duckdb", NULL);
    fixture->object_store =
        wyrebox_local_object_store_new (fixture->object_root, &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_runtime_prepare_catalog (
            fixture->journal_root, fixture->catalog_path, FALSE, &error));
    g_assert_no_error (error);
    fixture_open (fixture);
}

static void
fixture_tear_down (Fixture *fixture, gconstpointer user_data)
{
    fixture_close (fixture);
    g_clear_object (&fixture->object_store);
    g_clear_pointer (&fixture->message, g_bytes_unref);
    remove_tree (fixture->root);
    g_clear_pointer (&fixture->catalog_path, g_free);
    g_clear_pointer (&fixture->journal_root, g_free);
    g_clear_pointer (&fixture->object_root, g_free);
    g_clear_pointer (&fixture->root, g_free);
}

static gboolean
deliver (Fixture *fixture, const gchar *delivery_id, const gchar *account_id,
    GError **error)
{
    const gchar *const recipients[] = { "user@example.test", NULL };
    g_auto (WyreboxEmlIngestResult) result = { 0 };

    return wyrebox_eml_ingestor_ingest_delivery_bytes (fixture->ingestor,
               fixture->message, delivery_id, NULL, account_id,
               "sender@example.test", recipients, &result, error);
}

/*
 * Lists the journal as "D" for MessageDelivered, "A" for MessageAppended,
 * "M" for DerivedViewMembershipChanged, "I:<account>:<namespace id>:<guid>"
 * for the MailboxIdentityAssigned record of a mailbox and
 * "V:<account>:<view id>:<guid>" for that of a derived view, joined by
 * spaces.
 */
static gchar *
journal_summary (Fixture *fixture)
{
    g_autoptr (WyreboxJournalReader) reader = NULL;
    g_autoptr (GError) error = NULL;
    g_autoptr (GString) summary = g_string_new (NULL);

    reader = wyrebox_journal_reader_new (fixture->journal_root, &error);
    g_assert_no_error (error);
    for (;;) {
        g_auto (WyreboxJournalRecord) record = { 0 };
        gboolean eof = FALSE;

        if (!wyrebox_journal_reader_read_next (reader, &record, &eof,
            &error)) {
            g_assert_no_error (error);
            g_assert_true (eof);
            return g_string_free (g_steal_pointer (&summary), FALSE);
        }
        if (summary->len > 0)
            g_string_append_c (summary, ' ');
        if (record.event_type == WYREBOX_JOURNAL_EVENT_MESSAGE_DELIVERED) {
            g_string_append (summary, "D");
        } else if (record.event_type ==
            WYREBOX_JOURNAL_EVENT_MESSAGE_APPENDED) {
            g_string_append (summary, "A");
        } else if (record.event_type ==
            WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED) {
            g_auto (WyreboxMailboxIdentityAssignedPayload) payload = { 0 };

            g_assert_true (wyrebox_mailbox_identity_assigned_payload_decode (
                    record.payload, &payload, &error));
            g_assert_no_error (error);
            g_assert_true (payload.namespace_kind ==
                WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX ||
                payload.namespace_kind ==
                WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW);
            g_string_append_printf (summary, "%s:%s:%s:%s",
                payload.namespace_kind ==
                WYREBOX_MAILBOX_IDENTITY_NAMESPACE_DERIVED_VIEW ? "V" : "I",
                payload.account_id, payload.namespace_id,
                payload.mailbox_guid);
        } else if (record.event_type ==
            WYREBOX_JOURNAL_EVENT_DERIVED_VIEW_MEMBERSHIP_CHANGED) {
            g_string_append (summary, "M");
        } else {
            g_string_append_printf (summary, "?%d", record.event_type);
        }
    }
}

static guint
count_words (const gchar *summary, const gchar *prefix)
{
    g_auto (GStrv) words = g_strsplit (summary, " ", -1);
    guint count = 0;

    for (gsize i = 0; words[i] != NULL; i++) {
        if (g_str_has_prefix (words[i], prefix))
            count++;
    }

    return count;
}

#define GUID(n) "01890a5d-ac96-7000-8000-00000000000" #n

typedef struct
{
    Fixture *fixture;
    gint *waiting;
    gchar *delivery_id;
    gboolean ok;
} DeliveryThread;

static gpointer
deliver_in_thread (gpointer user_data)
{
    DeliveryThread *thread = user_data;
    g_autoptr (GError) error = NULL;

    g_atomic_int_dec_and_test (thread->waiting);
    while (g_atomic_int_get (thread->waiting) > 0)
        g_thread_yield ();
    thread->ok = deliver (thread->fixture, thread->delivery_id, "account-1",
            &error);
    g_assert_no_error (error);

    return NULL;
}

static void
test_concurrent_first_deliveries_append_one_identity (Fixture *fixture,
    gconstpointer user_data)
{
    DeliveryThread threads[6] = { 0 };
    GThread *handles[G_N_ELEMENTS (threads)] = { 0 };
    gint waiting = G_N_ELEMENTS (threads);
    g_autofree gchar *summary = NULL;

    for (gsize i = 0; i < G_N_ELEMENTS (threads); i++) {
        threads[i].fixture = fixture;
        threads[i].waiting = &waiting;
        threads[i].delivery_id = g_strdup_printf ("delivery-%zu", i);
        handles[i] = g_thread_new ("deliver", deliver_in_thread, &threads[i]);
    }
    for (gsize i = 0; i < G_N_ELEMENTS (threads); i++) {
        g_thread_join (handles[i]);
        g_assert_true (threads[i].ok);
        g_free (threads[i].delivery_id);
    }

    summary = journal_summary (fixture);
    g_assert_cmpuint (count_words (summary, "I:"), ==, 1);
    g_assert_cmpuint (count_words (summary, "D"), ==, 6);
    /* The identity precedes every delivery that uses the mailbox. */
    g_assert_true (g_str_has_prefix (summary,
        "I:account-1:inbox:account-1:" GUID (1) " D"));
}

static void
test_retried_delivery_appends_no_identity (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *summary = NULL;

    g_assert_true (deliver (fixture, "delivery-1", "account-1", &error));
    g_assert_no_error (error);
    g_assert_true (deliver (fixture, "delivery-1", "account-1", &error));
    g_assert_no_error (error);

    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==,
        "I:account-1:inbox:account-1:" GUID (1) " D");
}

static void
test_two_accounts_get_distinct_identities (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *summary = NULL;

    g_assert_true (deliver (fixture, "delivery-1", "account-1", &error));
    g_assert_no_error (error);
    g_assert_true (deliver (fixture, "delivery-2", "account-2", &error));
    g_assert_no_error (error);
    g_assert_true (deliver (fixture, "delivery-3", "account-1", &error));
    g_assert_no_error (error);

    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==,
        "I:account-1:inbox:account-1:" GUID (1) " D "
        "I:account-2:inbox:account-2:" GUID (2) " D D");
}

static void
exec_catalog_sql (const gchar *catalog_path, const gchar *sql)
{
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;

    g_assert_cmpint (duckdb_open (catalog_path, &database), ==,
        DuckDBSuccess);
    g_assert_cmpint (duckdb_connect (database, &connection), ==,
        DuckDBSuccess);
    g_assert_cmpint (duckdb_query (connection, sql, NULL), ==, DuckDBSuccess);
    duckdb_disconnect (&connection);
    duckdb_close (&database);
}

static void
test_seeded_inbox_uses_its_mailbox_id (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *summary = NULL;

    /* The materialization keeps the catalog open; reopen around the seed. */
    fixture_close (fixture);
    exec_catalog_sql (fixture->catalog_path,
        "INSERT INTO accounts (account_id) VALUES ('account-b');"
        "INSERT INTO mailboxes (mailbox_id, account_id, imap_name, "
        "is_selectable, is_visible) "
        "VALUES ('inbox-b', 'account-b', 'INBOX', TRUE, TRUE);");
    fixture_open (fixture);

    g_assert_true (deliver (fixture, "delivery-1", "account-b", &error));
    g_assert_no_error (error);
    g_assert_true (deliver (fixture, "delivery-2", "account-b", &error));
    g_assert_no_error (error);

    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==, "I:account-b:inbox-b:" GUID (1) " D D");
}

static void
test_known_account_skips_the_catalog (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *summary = NULL;

    g_assert_true (deliver (fixture, "delivery-1", "account-1", &error));
    g_assert_no_error (error);

    /*
     * Break the INBOX lookup: a delivery that resolved it again would fail,
     * so this one must take the registry fast path.
     */
    fixture_close (fixture);
    exec_catalog_sql (fixture->catalog_path,
        "DROP TABLE mailboxes CASCADE;");
    fixture_open (fixture);
    g_assert_true (deliver (fixture, "delivery-2", "account-1", &error));
    g_assert_no_error (error);

    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==,
        "I:account-1:inbox:account-1:" GUID (1) " D D");
}

static gboolean
fail_nth_append (const char *journal_root_dir, gpointer user_data,
    GError **error)
{
    gint *countdown = user_data;

    (*countdown)--;
    if (*countdown != 0)
        return TRUE;

    g_set_error (error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "disk full");
    return FALSE;
}

static void
test_crash_between_appends_leaves_one_identity (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *summary = NULL;
    gint countdown = 2;

    /* The identity is appended, then the delivery append fails. */
    wyrebox_journal_writer_set_test_append_hook (fixture->writer,
        fail_nth_append, &countdown, NULL);
    g_assert_false (deliver (fixture, "delivery-1", "account-1", &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    g_clear_error (&error);

    /* Restart, then Postfix retries the same delivery. */
    fixture_close (fixture);
    fixture_open (fixture);
    g_assert_true (deliver (fixture, "delivery-1", "account-1", &error));
    g_assert_no_error (error);

    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==,
        "I:account-1:inbox:account-1:" GUID (1) " D");
    g_assert_cmpint (fixture->guid_counter, ==, 1);
}

static void
test_torn_identity_after_committed_records_is_recovered (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *segment = NULL;
    g_autofree gchar *summary = NULL;
    GStatBuf st = { 0 };
    guint64 safe_end = 0;
    guint64 safe_sequence = 0;
    gint countdown = 2;

    g_assert_true (deliver (fixture, "delivery-1", "account-1", &error));
    g_assert_no_error (error);

    wyrebox_journal_writer_set_test_append_hook (fixture->writer,
        fail_nth_append, &countdown, NULL);
    g_assert_false (deliver (fixture, "delivery-2", "account-2", &error));
    g_clear_error (&error);
    fixture_close (fixture);

    segment = g_build_filename (fixture->journal_root, JOURNAL_SEGMENT_NAME,
            NULL);
    g_assert_cmpint (g_stat (segment, &st), ==, 0);
    g_assert_cmpint (truncate (segment, st.st_size - 3), ==, 0);
    g_assert_true (wyrebox_journal_writer_recover_torn_suffix (
            fixture->journal_root, &safe_end, &safe_sequence, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (safe_sequence, ==, 2);

    fixture_open (fixture);
    g_assert_true (deliver (fixture, "delivery-2", "account-2", &error));
    g_assert_no_error (error);

    /* The torn GUID was never durable, so a fresh one is minted. */
    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==,
        "I:account-1:inbox:account-1:" GUID (1) " D "
        "I:account-2:inbox:account-2:" GUID (3) " D");
}

static void
test_failed_identity_append_is_temporary (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonDeliveryIngestionService) service = NULL;
    g_auto (WyreboxDaemonDeliveryIngestionRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    g_auto (WyreboxPostfixPipeDecision) pipe_decision = { 0 };
    g_auto (WyreboxPostfixLmtpReply) lmtp_reply = { 0 };
    g_autofree gchar *summary = NULL;
    const gchar *recipients[] = { "user@example.test", NULL };
    gint countdown = 1;

    g_assert_true (wyrebox_daemon_delivery_ingestion_request_init (&request,
        "delivery-1", "queue-1", "sender@example.test", recipients,
        fixture->message, &error));
    g_assert_no_error (error);
    service = wyrebox_daemon_delivery_ingestion_service_new_with_ingestor (
        fixture->ingestor);

    wyrebox_journal_writer_set_test_append_hook (fixture->writer,
        fail_nth_append, &countdown, NULL);
    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "mailbox identity append for account-1 failed: disk full");
    g_assert_true (wyrebox_daemon_delivery_ingestion_dispatch (service,
        "request-1", "postfix", "account-1", "postfix", "correlation-1",
        &request, &frame, &error));
    g_test_assert_expected_messages ();
    g_assert_no_error (error);

    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_TEMPORARY_FAILURE);
    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==, "");

    g_assert_true (wyrebox_postfix_pipe_decision_init_from_response (
            &pipe_decision, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (pipe_decision.exit_status, ==, EX_TEMPFAIL);
    g_assert_true (wyrebox_postfix_lmtp_reply_init_from_response (
            &lmtp_reply, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (lmtp_reply.reply_code, ==, 451);
}

/*
 * Journals deliveries the way a daemon without mailbox identities did. The
 * pre-append function stays removed until fixture_open() installs it again.
 */
static void
deliver_unminted (Fixture *fixture, const gchar *delivery_id,
    const gchar *account_id)
{
    g_autoptr (GError) error = NULL;

    wyrebox_eml_ingestor_set_pre_append_func (fixture->ingestor, NULL, NULL,
        NULL);
    g_assert_true (deliver (fixture, delivery_id, account_id, &error));
    g_assert_no_error (error);
}

/* Journals an APPEND the way a daemon without mailbox identities did. */
static void
journal_append_unminted (Fixture *fixture, const gchar *account_id,
    const gchar *mailbox_id)
{
    WyreboxMessageAppendedPayload payload = {
        .account_id = (char *)account_id,
        .mailbox_id = (char *)mailbox_id,
        .uidvalidity = 1,
        .uid = 1,
        .object_key =
            (char *)"sha256:"
            "0000000000000000000000000000000000000000000000000000000000000000",
        .size_bytes = 1,
    };
    g_autoptr (GBytes) bytes = NULL;
    g_autoptr (GError) error = NULL;
    guint64 offset = 0;
    guint64 sequence = 0;

    bytes = wyrebox_message_appended_payload_encode (&payload, &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_journal_writer_append (fixture->writer,
        WYREBOX_JOURNAL_EVENT_MESSAGE_APPENDED, bytes, &offset, &sequence,
        &error));
    g_assert_no_error (error);
}

static guint
adopt (Fixture *fixture)
{
    g_autoptr (GError) error = NULL;
    guint adopted = G_MAXUINT;

    if (fixture->whole_journal) {
        g_assert_true (wyrebox_daemon_mailbox_identity_adopt (
                fixture->minter, fixture->materialization, fixture->writer,
                fixture->journal_root, &adopted, &error));
    } else {
        g_assert_true (wyrebox_daemon_mailbox_identity_adopt_scanned (
                fixture->minter, fixture->materialization, fixture->writer,
                fixture->journal_root, fixture->scan, &adopted, &error));
    }
    g_assert_no_error (error);
    return adopted;
}

static void
test_adoption_mints_every_unidentified_key (Fixture *fixture,
    gconstpointer user_data)
{
    g_autofree gchar *summary = NULL;
    g_autofree gchar *again = NULL;

    fixture->whole_journal = GPOINTER_TO_INT (user_data);
    deliver_unminted (fixture, "delivery-1", "account-1");
    deliver_unminted (fixture, "delivery-2", "account-1");
    deliver_unminted (fixture, "delivery-3", "account-2");
    journal_append_unminted (fixture, "account-4", "inbox:account-4");
    journal_append_unminted (fixture, "account-1", "sent-1");
    fixture_close (fixture);
    exec_catalog_sql (fixture->catalog_path,
        "INSERT INTO accounts (account_id) VALUES ('account-3');"
        "INSERT INTO mailboxes (mailbox_id, account_id, imap_name, "
        "is_selectable, is_visible) "
        "VALUES ('archive-3', 'account-3', 'Archive', TRUE, TRUE);");
    fixture_open (fixture);

    /* Catalog rows first, then journal keys in journal order. */
    g_assert_cmpuint (adopt (fixture), ==, 5);
    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==,
        "D D D A A "
        "I:account-3:archive-3:" GUID (1) " "
        "I:account-1:inbox:account-1:" GUID (2) " "
        "I:account-2:inbox:account-2:" GUID (3) " "
        "I:account-4:inbox:account-4:" GUID (4) " "
        "I:account-1:sent-1:" GUID (5));

    /* A restart adopts nothing. */
    fixture_close (fixture);
    fixture_open (fixture);
    g_assert_cmpuint (adopt (fixture), ==, 0);
    again = journal_summary (fixture);
    g_assert_cmpstr (again, ==, summary);
}

static void
test_adoption_uses_seeded_inbox_id (Fixture *fixture, gconstpointer user_data)
{
    g_autofree gchar *summary = NULL;

    deliver_unminted (fixture, "delivery-1", "account-b");
    /* An APPEND to the fallback id, journaled before it was refused. */
    journal_append_unminted (fixture, "account-b", "inbox:account-b");
    fixture_close (fixture);
    exec_catalog_sql (fixture->catalog_path,
        "INSERT INTO accounts (account_id) VALUES ('account-b');"
        "INSERT INTO mailboxes (mailbox_id, account_id, imap_name, "
        "is_selectable, is_visible) "
        "VALUES ('inbox-b', 'account-b', 'INBOX', TRUE, TRUE);");
    fixture_open (fixture);

    g_assert_cmpuint (adopt (fixture), ==, 1);
    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==, "D A I:account-b:inbox-b:" GUID (1));
}

static gchar *
catalog_identities (Fixture *fixture)
{
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;
    duckdb_result result;
    char *value = NULL;
    gchar *identities = NULL;

    g_assert_true (wyrebox_duckdb_open_shared (fixture->catalog_path,
        &database, NULL));
    g_assert_cmpint (duckdb_connect (database, &connection), ==,
        DuckDBSuccess);
    g_assert_cmpint (duckdb_query (connection,
        "SELECT COALESCE(string_agg(account_id || ':' || namespace_id, ' ' "
        "ORDER BY account_id, namespace_id), '') FROM mailbox_identities;",
        &result), ==, DuckDBSuccess);
    value = duckdb_value_varchar (&result, 0, 0);
    identities = g_strdup (value);
    duckdb_free (value);
    duckdb_destroy_result (&result);
    duckdb_disconnect (&connection);
    duckdb_close (&database);
    return identities;
}

static void
test_adoption_reaches_held_account (Fixture *fixture, gconstpointer user_data)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *identities = NULL;

    /* The APPEND to a missing mailbox holds account-1 before its INBOX. */
    journal_append_unminted (fixture, "account-1", "sent-1");
    deliver_unminted (fixture, "delivery-1", "account-1");
    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "delivery materialization held account account-1*");
    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            fixture->materialization, &error));
    g_assert_no_error (error);
    g_test_assert_expected_messages ();

    g_assert_cmpuint (adopt (fixture), ==, 2);
    /* Still held; the repeated failure is not logged again. */
    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            fixture->materialization, &error));
    g_assert_no_error (error);

    identities = catalog_identities (fixture);
    g_assert_cmpstr (identities, ==,
        "account-1:inbox:account-1 account-1:sent-1");
}

/*
 * An INBOX the catalog cannot resolve, here two case variants and no row
 * named exactly INBOX (#323), is skipped with a warning instead of failing
 * startup: delivery materialization holds that account (ADR 0003).
 */
static void
test_adoption_skips_ambiguous_inbox (Fixture *fixture,
    gconstpointer user_data)
{
    g_autofree gchar *identities = NULL;

    fixture->whole_journal = GPOINTER_TO_INT (user_data);
    deliver_unminted (fixture, "delivery-1", "account-1");
    fixture_close (fixture);
    exec_catalog_sql (fixture->catalog_path,
        "INSERT OR IGNORE INTO accounts (account_id) VALUES ('account-1');"
        "INSERT INTO mailboxes (mailbox_id, account_id, imap_name, "
        "is_selectable, is_visible) VALUES "
        "('mb-a', 'account-1', 'Inbox', TRUE, TRUE),"
        "('mb-b', 'account-1', 'inbox', TRUE, TRUE);");
    fixture_open (fixture);

    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "mailbox identity adoption skipped the INBOX of account account-1*"
        "differ only in case*");
    g_assert_cmpuint (adopt (fixture), ==, 2);
    g_test_assert_expected_messages ();

    identities = catalog_identities (fixture);
    g_assert_cmpstr (identities, ==, "");
    g_assert_true (wyrebox_mailbox_identity_minter_lookup (fixture->minter,
        "account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX, "mb-a",
        NULL));
    g_assert_false (wyrebox_mailbox_identity_minter_lookup (fixture->minter,
        "account-1", WYREBOX_MAILBOX_IDENTITY_NAMESPACE_MAILBOX,
        "inbox:account-1", NULL));
}

static void
test_adoption_refuses_unusable_account (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (GError) error = NULL;

    journal_append_unminted (fixture, "account-\xff", "sent-1");
    g_assert_false (wyrebox_daemon_mailbox_identity_adopt (fixture->minter,
        fixture->materialization, fixture->writer, fixture->journal_root,
        NULL, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_assert_true (g_utf8_validate (error->message, -1, NULL));
    g_assert_nonnull (strstr (error->message, "account-\\377"));
}

static gchar *
segment_path (Fixture *fixture)
{
    return g_build_filename (fixture->journal_root, JOURNAL_SEGMENT_NAME,
               NULL);
}

/*
 * Moves the journal segment aside and puts a segment of the same size that
 * holds no record in its place, so any read of the journal fails. The open
 * writer keeps appending to the moved file.
 */
static void
swap_segment_for_junk (Fixture *fixture)
{
    g_autofree gchar *path = segment_path (fixture);
    g_autofree gchar *saved = g_strconcat (path, ".saved", NULL);
    g_autofree gchar *junk = NULL;
    g_autoptr (GError) error = NULL;
    GStatBuf st;

    g_assert_cmpint (g_stat (path, &st), ==, 0);
    g_assert_cmpint (st.st_size, >, 0);
    g_assert_cmpint (g_rename (path, saved), ==, 0);
    junk = g_malloc (st.st_size);
    memset (junk, 'x', st.st_size);
    g_assert_true (g_file_set_contents (path, junk, st.st_size, &error));
    g_assert_no_error (error);
}

static void
restore_segment (Fixture *fixture)
{
    g_autofree gchar *path = segment_path (fixture);
    g_autofree gchar *saved = g_strconcat (path, ".saved", NULL);

    g_assert_cmpint (g_rename (saved, path), ==, 0);
}

/* Inverts one byte of the journal segment; a second call restores it. */
static void
flip_segment_byte (Fixture *fixture, goffset offset)
{
    g_autofree gchar *path = segment_path (fixture);
    guint8 byte = 0;
    int fd = open (path, O_RDWR | O_CLOEXEC);

    g_assert_cmpint (fd, >=, 0);
    g_assert_cmpint (pread (fd, &byte, 1, offset), ==, 1);
    byte ^= 0xff;
    g_assert_cmpint (pwrite (fd, &byte, 1, offset), ==, 1);
    g_assert_cmpint (close (fd), ==, 0);
}

static void
test_adoption_restart_does_not_read_journal (Fixture *fixture,
    gconstpointer user_data)
{
    g_autofree gchar *summary = NULL;
    g_autofree gchar *again = NULL;

    deliver_unminted (fixture, "delivery-1", "account-1");
    deliver_unminted (fixture, "delivery-2", "account-2");
    journal_append_unminted (fixture, "account-1", "sent-1");
    g_assert_cmpuint (adopt (fixture), ==, 3);
    summary = journal_summary (fixture);

    /* The minter's rebuild read the journal; adoption reads none of it. */
    fixture_close (fixture);
    fixture_open (fixture);
    swap_segment_for_junk (fixture);
    g_assert_cmpuint (adopt (fixture), ==, 0);
    restore_segment (fixture);

    again = journal_summary (fixture);
    g_assert_cmpstr (again, ==, summary);
}

static void
test_adoption_mints_scanned_keys_without_rereading (Fixture *fixture,
    gconstpointer user_data)
{
    g_autofree gchar *summary = NULL;

    deliver_unminted (fixture, "delivery-1", "account-1");
    journal_append_unminted (fixture, "account-2", "inbox:account-2");
    journal_append_unminted (fixture, "account-1", "sent-1");
    deliver_unminted (fixture, "delivery-2", "account-1");
    fixture_close (fixture);
    fixture_open (fixture);

    swap_segment_for_junk (fixture);
    g_assert_cmpuint (adopt (fixture), ==, 3);
    restore_segment (fixture);

    /* Journal keys keep their journal order. */
    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==,
        "D A A D "
        "I:account-1:inbox:account-1:" GUID (1) " "
        "I:account-2:inbox:account-2:" GUID (2) " "
        "I:account-1:sent-1:" GUID (3));
}

static void
test_adoption_reads_only_records_after_the_rebuild (Fixture *fixture,
    gconstpointer user_data)
{
    g_autofree gchar *summary = NULL;

    deliver_unminted (fixture, "delivery-1", "account-1");
    deliver_unminted (fixture, "delivery-2", "account-2");
    fixture_close (fixture);
    fixture_open (fixture);
    /* Appended after the rebuild, as a first catch-up's refresh would. */
    journal_append_unminted (fixture, "account-3", "sent-3");

    /*
     * Corrupts the first record. Adoption re-validates only the last record
     * the rebuild read, then reads on from there.
     */
    flip_segment_byte (fixture, 0);
    g_assert_cmpuint (adopt (fixture), ==, 3);
    flip_segment_byte (fixture, 0);

    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==,
        "D D A "
        "I:account-1:inbox:account-1:" GUID (1) " "
        "I:account-2:inbox:account-2:" GUID (2) " "
        "I:account-3:sent-3:" GUID (3));
}

static void
test_adoption_fails_at_scanned_undecodable_record (Fixture *fixture,
    gconstpointer user_data)
{
    g_auto (WyreboxMessageAppendedPayload) payload = { 0 };
    g_autoptr (GBytes) garbage = g_bytes_new_static ("garbage", 7);
    g_autoptr (GError) expected = NULL;
    g_autoptr (GError) error = NULL;
    g_autofree gchar *summary = NULL;
    guint64 offset = 0;
    guint64 sequence = 0;
    guint adopted = G_MAXUINT;

    journal_append_unminted (fixture, "account-1", "sent-1");
    g_assert_true (wyrebox_journal_writer_append (fixture->writer,
        WYREBOX_JOURNAL_EVENT_MESSAGE_APPENDED, garbage, &offset, &sequence,
        &error));
    g_assert_no_error (error);
    journal_append_unminted (fixture, "account-2", "sent-2");
    fixture_close (fixture);
    fixture_open (fixture);

    /* Keys before the record are adopted, then its decode error fails. */
    g_assert_false (wyrebox_message_appended_payload_decode (garbage,
        &payload, &expected));
    g_assert_false (wyrebox_daemon_mailbox_identity_adopt_scanned (
            fixture->minter, fixture->materialization, fixture->writer,
            fixture->journal_root, fixture->scan, &adopted, &error));
    g_assert_error (error, expected->domain, expected->code);
    g_assert_cmpstr (error->message, ==, expected->message);

    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==, "A A A I:account-1:sent-1:" GUID (1));
}

static void
test_adoption_refuses_scanned_unusable_account (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (GError) error = NULL;

    journal_append_unminted (fixture, "account-\xff", "sent-1");
    fixture_close (fixture);
    fixture_open (fixture);

    g_assert_false (wyrebox_daemon_mailbox_identity_adopt_scanned (
            fixture->minter, fixture->materialization, fixture->writer,
            fixture->journal_root, fixture->scan, NULL, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_assert_true (g_utf8_validate (error->message, -1, NULL));
    g_assert_nonnull (strstr (error->message, "account-\\377"));
}

static void
test_adoption_refuses_unattached_scan (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxDaemonMailboxIdentityAdoptionScan) unattached = NULL;
    g_autoptr (GError) error = NULL;
    g_autofree gchar *summary = NULL;

    deliver_unminted (fixture, "delivery-1", "account-1");
    fixture_close (fixture);
    fixture_open (fixture);

    /* A scan that saw no rebuild would skip the journal's keys. */
    unattached = wyrebox_daemon_mailbox_identity_adoption_scan_new ();
    g_assert_false (wyrebox_daemon_mailbox_identity_adopt_scanned (
            fixture->minter, fixture->materialization, fixture->writer,
            fixture->journal_root, unattached, NULL, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);

    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==, "D");
}

static void
test_adoption_refuses_scan_of_another_rebuild (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (WyreboxJournalWriter) other_writer = NULL;
    g_autoptr (WyreboxMailboxIdentityMinter) other_minter = NULL;
    g_autoptr (GError) error = NULL;
    g_autofree gchar *other_root = g_build_filename (fixture->root,
            "other-journal", NULL);
    g_autofree gchar *summary = NULL;
    gint other_counter = 0;

    deliver_unminted (fixture, "delivery-1", "account-1");
    fixture_close (fixture);
    fixture_open (fixture);

    /* The fixture's scan saw a record past the other minter's empty rebuild. */
    other_writer = wyrebox_journal_writer_new (other_root, &error);
    g_assert_no_error (error);
    other_minter = wyrebox_mailbox_identity_minter_new (other_root,
            other_writer, generate_guid, &other_counter, NULL, &error);
    g_assert_no_error (error);
    g_assert_false (wyrebox_daemon_mailbox_identity_adopt_scanned (
            other_minter, fixture->materialization, other_writer, other_root,
            fixture->scan, NULL, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_assert_cmpuint (wyrebox_journal_writer_get_durable_end (other_writer),
        ==, 0);

    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==, "D");
}

/*
 * A refresh function that refreshes the derived view "view-1" of each
 * account through a derived-view materializer whose identity function is
 * wyrebox_daemon_mailbox_identity_mint_derived_view(), as wyreboxd wires the
 * Wirelog views. While @fail_after_mint is positive, each call mints and then
 * fails, so the materializer rolls back after the identity is durable.
 */
typedef struct
{
    WyreboxDerivedViewMaterializer *materializer;
    WyreboxMailboxIdentityMinter *minter;
    gint fail_after_mint;
} ViewRefresh;

static void
view_refresh_free (gpointer data)
{
    ViewRefresh *refresh = data;

    g_clear_object (&refresh->materializer);
    g_clear_object (&refresh->minter);
    g_free (refresh);
}

static gboolean
mint_view_then_maybe_fail (const gchar *account_id, const gchar *view_id,
    gpointer user_data, gchar **out_guid, guint64 *out_journal_offset,
    guint64 *out_journal_sequence, GError **error)
{
    ViewRefresh *refresh = user_data;

    if (!wyrebox_daemon_mailbox_identity_mint_derived_view (account_id,
        view_id, refresh->minter, out_guid, out_journal_offset,
        out_journal_sequence, error))
        return FALSE;
    if (refresh->fail_after_mint <= 0)
        return TRUE;

    refresh->fail_after_mint--;
    g_clear_pointer (out_guid, g_free);
    g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
        "view write failed after the identity was minted");
    return FALSE;
}

static gboolean
refresh_view (const char *account_id, gpointer user_data, GError **error)
{
    ViewRefresh *refresh = user_data;
    g_autoptr (GPtrArray) memberships = g_ptr_array_new ();
    g_autoptr (GPtrArray) changes = NULL;

    return wyrebox_derived_view_materializer_refresh_memberships_with_changes
               (refresh->materializer, account_id, "view-1", "View One",
               "wirelog:view-1",
               "sha256:"
               "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
               1000, memberships, &changes, error);
}

static ViewRefresh *
install_view_refresh (Fixture *fixture)
{
    g_autoptr (GError) error = NULL;
    ViewRefresh *refresh = g_new0 (ViewRefresh, 1);

    refresh->materializer = wyrebox_derived_view_materializer_new_duckdb (
        fixture->catalog_path, &error);
    g_assert_no_error (error);
    refresh->minter = g_object_ref (fixture->minter);
    wyrebox_derived_view_materializer_set_identity_func (
        refresh->materializer, mint_view_then_maybe_fail, refresh, NULL);
    wyrebox_daemon_delivery_materialization_set_refresh_func (
        fixture->materialization, refresh_view, refresh, view_refresh_free);
    return refresh;
}

static void
catch_up (Fixture *fixture)
{
    g_autoptr (GError) error = NULL;

    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            fixture->materialization, &error));
    g_assert_no_error (error);
}

/*
 * Lists the identity rows as "<kind>:<namespace id>=<guid>@<offset>:<seq>",
 * the derived_views rows and the checkpoint sequence.
 */
static gchar *
view_state (Fixture *fixture)
{
    duckdb_database database = NULL;
    duckdb_connection connection = NULL;
    duckdb_result result;
    char *identities = NULL;
    char *views = NULL;
    char *checkpoint = NULL;
    gchar *state = NULL;

    g_assert_true (wyrebox_duckdb_open_shared (fixture->catalog_path,
        &database, NULL));
    g_assert_cmpint (duckdb_connect (database, &connection), ==,
        DuckDBSuccess);
    g_assert_cmpint (duckdb_query (connection,
        "SELECT (SELECT COALESCE(string_agg(namespace_kind || ':' || "
        "namespace_id || '=' || mailbox_guid || '@' || journal_offset || ':' "
        "|| journal_sequence, ' ' ORDER BY namespace_kind, namespace_id), '') "
        "FROM mailbox_identities), "
        "(SELECT COALESCE(string_agg(view_id, ' ' ORDER BY view_id), '') "
        "FROM derived_views), "
        "(SELECT COALESCE(MAX(journal_sequence)::VARCHAR, '') "
        "FROM materialization_checkpoint);", &result), ==, DuckDBSuccess);
    identities = duckdb_value_varchar (&result, 0, 0);
    views = duckdb_value_varchar (&result, 1, 0);
    checkpoint = duckdb_value_varchar (&result, 2, 0);
    state = g_strdup_printf ("identities[%s] views[%s] checkpoint[%s]",
            identities, views, checkpoint);
    duckdb_free (identities);
    duckdb_free (views);
    duckdb_free (checkpoint);
    duckdb_destroy_result (&result);
    duckdb_disconnect (&connection);
    duckdb_close (&database);
    return state;
}

/* Finds the start offset of the record with @sequence. */
static guint64
record_offset (Fixture *fixture, guint64 sequence)
{
    g_autoptr (WyreboxJournalReader) reader = NULL;
    g_autoptr (GError) error = NULL;

    reader = wyrebox_journal_reader_new (fixture->journal_root, &error);
    g_assert_no_error (error);
    for (;;) {
        g_auto (WyreboxJournalRecord) record = { 0 };
        gboolean eof = FALSE;

        g_assert_true (wyrebox_journal_reader_read_next (reader, &record,
            &eof, &error));
        g_assert_no_error (error);
        if (record.sequence == sequence)
            return record.offset;
    }
}

static gchar *
expected_view_state (Fixture *fixture, const gchar *view_guid,
    guint64 checkpoint)
{
    return g_strdup_printf ("identities[derived_view:view-1=%s@%"
               G_GUINT64_FORMAT ":3 mailbox:inbox:account-1=" GUID (1)
               "@0:1] views[view-1] checkpoint[%" G_GUINT64_FORMAT "]",
               view_guid, record_offset (fixture, 3), checkpoint);
}

static void
test_view_identity_applied_by_refresh (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *summary = NULL;
    g_autofree gchar *state = NULL;
    g_autofree gchar *expected = NULL;
    g_autofree gchar *again = NULL;
    g_autofree gchar *replayed = NULL;
    g_autofree gchar *replayed_expected = NULL;

    install_view_refresh (fixture);
    g_assert_true (deliver (fixture, "delivery-1", "account-1", &error));
    g_assert_no_error (error);

    g_test_expect_message (NULL, G_LOG_LEVEL_MESSAGE,
        "minted mailbox identity " GUID (2)
        " for derived view view-1 of account-1");
    catch_up (fixture);
    g_test_assert_expected_messages ();

    /* The refresh wrote the identity with its view; no delivery followed. */
    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==,
        "I:account-1:inbox:account-1:" GUID (1) " D "
        "V:account-1:view-1:" GUID (2));
    state = view_state (fixture);
    expected = expected_view_state (fixture, GUID (2), 2);
    g_assert_cmpstr (state, ==, expected);

    /* Refreshing again appends nothing. */
    wyrebox_daemon_delivery_materialization_queue_refresh (
        fixture->materialization, "account-1");
    catch_up (fixture);
    again = journal_summary (fixture);
    g_assert_cmpstr (again, ==, summary);

    /* Replay found the row the refresh wrote and only moved the checkpoint. */
    replayed = view_state (fixture);
    replayed_expected = expected_view_state (fixture, GUID (2), 3);
    g_assert_cmpstr (replayed, ==, replayed_expected);
}

static void
test_view_refresh_rollback_leaves_orphan_identity (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *summary = NULL;
    g_autofree gchar *failed = NULL;
    g_autofree gchar *state = NULL;
    g_autofree gchar *expected = NULL;
    g_autofree gchar *again = NULL;
    ViewRefresh *refresh = install_view_refresh (fixture);

    refresh->fail_after_mint = 1;
    g_assert_true (deliver (fixture, "delivery-1", "account-1", &error));
    g_assert_no_error (error);

    g_test_expect_message (NULL, G_LOG_LEVEL_MESSAGE,
        "minted mailbox identity*");
    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "delivery materialization held account account-1 at virtual mailbox "
        "refresh: view write failed after the identity was minted*");
    catch_up (fixture);
    g_test_assert_expected_messages ();

    /* The identity record is durable, but neither row was committed. */
    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==,
        "I:account-1:inbox:account-1:" GUID (1) " D "
        "V:account-1:view-1:" GUID (2));
    failed = view_state (fixture);
    g_assert_cmpstr (failed, ==,
        "identities[mailbox:inbox:account-1=" GUID (1) "@0:1] views[] "
        "checkpoint[2]");

    /* The retry pass applies the orphan record, then refreshes. */
    catch_up (fixture);
    again = journal_summary (fixture);
    g_assert_cmpstr (again, ==, summary);
    g_assert_cmpint (fixture->guid_counter, ==, 2);
    state = view_state (fixture);
    expected = expected_view_state (fixture, GUID (2), 3);
    g_assert_cmpstr (state, ==, expected);
}

static void
test_view_identity_append_failure_holds_refresh (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *failed = NULL;
    g_autofree gchar *summary = NULL;
    g_autofree gchar *state = NULL;
    g_autofree gchar *expected = NULL;
    gint countdown = 1;

    install_view_refresh (fixture);
    g_assert_true (deliver (fixture, "delivery-1", "account-1", &error));
    g_assert_no_error (error);

    /* The next append is the view's identity, during the refresh. */
    wyrebox_journal_writer_set_test_append_hook (fixture->writer,
        fail_nth_append, &countdown, NULL);
    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "mailbox identity append for account-1 failed: disk full");
    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "delivery materialization held account account-1 at virtual mailbox "
        "refresh: mailbox identity append failed*");
    catch_up (fixture);
    g_test_assert_expected_messages ();
    failed = view_state (fixture);
    g_assert_cmpstr (failed, ==,
        "identities[mailbox:inbox:account-1=" GUID (1) "@0:1] views[] "
        "checkpoint[2]");

    g_test_expect_message (NULL, G_LOG_LEVEL_MESSAGE,
        "minted mailbox identity*");
    catch_up (fixture);
    g_test_assert_expected_messages ();
    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==,
        "I:account-1:inbox:account-1:" GUID (1) " D "
        "V:account-1:view-1:" GUID (3));
    state = view_state (fixture);
    expected = expected_view_state (fixture, GUID (3), 2);
    g_assert_cmpstr (state, ==, expected);
}

static void
seed_derived_view (Fixture *fixture, const gchar *account_id,
    const gchar *view_id, const gchar *imap_name)
{
    g_autofree gchar *sql = g_strdup_printf (
        "INSERT OR IGNORE INTO accounts (account_id) VALUES ('%s');"
        "INSERT INTO derived_views (view_id, account_id, imap_name, "
        "definition_ref, is_selectable, is_visible) "
        "VALUES ('%s', '%s', '%s', 'wirelog:%s', TRUE, TRUE);",
        account_id, view_id, account_id, imap_name, view_id);

    exec_catalog_sql (fixture->catalog_path, sql);
}

static void
test_adoption_covers_derived_views (Fixture *fixture,
    gconstpointer user_data)
{
    g_autofree gchar *summary = NULL;
    g_autofree gchar *again = NULL;

    journal_append_unminted (fixture, "account-1", "sent-1");
    fixture_close (fixture);
    seed_derived_view (fixture, "account-3", "view-x", "View X");
    fixture_open (fixture);

    /* Catalog mailboxes, then catalog views, then journal keys. */
    g_assert_cmpuint (adopt (fixture), ==, 2);
    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==,
        "A V:account-3:view-x:" GUID (1) " I:account-1:sent-1:" GUID (2));

    fixture_close (fixture);
    fixture_open (fixture);
    g_assert_cmpuint (adopt (fixture), ==, 0);
    again = journal_summary (fixture);
    g_assert_cmpstr (again, ==, summary);
}

static void
test_adoption_refuses_unusable_view (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (GError) error = NULL;

    fixture_close (fixture);
    seed_derived_view (fixture, "account-1", "", "Empty");
    fixture_open (fixture);

    g_assert_false (wyrebox_daemon_mailbox_identity_adopt (fixture->minter,
        fixture->materialization, fixture->writer, fixture->journal_root,
        NULL, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_assert_nonnull (strstr (error->message,
        "derived view \"\" of account \"account-1\""));
}

static void
test_adoption_covers_view_of_held_account (Fixture *fixture,
    gconstpointer user_data)
{
    g_autoptr (GError) error = NULL;
    g_autofree gchar *summary = NULL;
    g_autofree gchar *state = NULL;
    g_autofree gchar *view_row = NULL;

    /* The APPEND to a missing mailbox holds account-1, so no refresh runs. */
    journal_append_unminted (fixture, "account-1", "sent-1");
    fixture_close (fixture);
    seed_derived_view (fixture, "account-1", "view-1", "View One");
    fixture_open (fixture);
    install_view_refresh (fixture);
    wyrebox_daemon_delivery_materialization_queue_refresh (
        fixture->materialization, "account-1");
    g_test_expect_message (NULL, G_LOG_LEVEL_WARNING,
        "delivery materialization held account account-1*");
    catch_up (fixture);
    g_test_assert_expected_messages ();

    g_assert_cmpuint (adopt (fixture), ==, 2);
    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==,
        "A V:account-1:view-1:" GUID (1) " I:account-1:sent-1:" GUID (2));

    /* Identity records apply although the account is still held. */
    g_assert_true (wyrebox_daemon_delivery_materialization_catch_up (
            fixture->materialization, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_daemon_delivery_materialization_is_retry_pending (
            fixture->materialization));
    state = view_state (fixture);
    view_row = g_strdup_printf ("identities[derived_view:view-1=%s@%"
            G_GUINT64_FORMAT ":2 ", GUID (1), record_offset (fixture, 2));
    g_assert_true (g_str_has_prefix (state, view_row));
}

static void
test_refresh_mints_pre_upgrade_configured_view (Fixture *fixture,
    gconstpointer user_data)
{
    g_autofree gchar *summary = NULL;
    g_autofree gchar *state = NULL;
    g_autofree gchar *again = NULL;

    /* A view row written before identities existed, still configured. */
    fixture_close (fixture);
    seed_derived_view (fixture, "account-1", "view-1", "View One");
    fixture_open (fixture);
    install_view_refresh (fixture);

    /* As at startup: the first pass refreshes, then adoption runs. */
    wyrebox_daemon_delivery_materialization_queue_refresh (
        fixture->materialization, "account-1");
    g_test_expect_message (NULL, G_LOG_LEVEL_MESSAGE,
        "minted mailbox identity " GUID (1)
        " for derived view view-1 of account-1");
    catch_up (fixture);
    g_test_assert_expected_messages ();
    g_assert_cmpuint (adopt (fixture), ==, 0);
    catch_up (fixture);

    summary = journal_summary (fixture);
    g_assert_cmpstr (summary, ==, "V:account-1:view-1:" GUID (1));
    state = view_state (fixture);
    g_assert_cmpstr (state, ==, "identities[derived_view:view-1=" GUID (1)
        "@0:1] views[view-1] checkpoint[1]");

    /* A restart appends nothing. */
    fixture_close (fixture);
    fixture_open (fixture);
    g_assert_cmpuint (adopt (fixture), ==, 0);
    again = journal_summary (fixture);
    g_assert_cmpstr (again, ==, summary);
}

#define ADD_MINTING_TEST(path, func) \
        g_test_add ("/daemon/mailbox-identity-minting/" path, Fixture, NULL, \
            fixture_set_up, func, fixture_tear_down)

int
main (int argc, char **argv)
{
    g_test_init (&argc, &argv, NULL);

    ADD_MINTING_TEST ("concurrent-first-deliveries-append-one-identity",
        test_concurrent_first_deliveries_append_one_identity);
    ADD_MINTING_TEST ("retried-delivery-appends-no-identity",
        test_retried_delivery_appends_no_identity);
    ADD_MINTING_TEST ("two-accounts-get-distinct-identities",
        test_two_accounts_get_distinct_identities);
    ADD_MINTING_TEST ("seeded-inbox-uses-its-mailbox-id",
        test_seeded_inbox_uses_its_mailbox_id);
    ADD_MINTING_TEST ("known-account-skips-the-catalog",
        test_known_account_skips_the_catalog);
    ADD_MINTING_TEST ("crash-between-appends-leaves-one-identity",
        test_crash_between_appends_leaves_one_identity);
    ADD_MINTING_TEST ("torn-identity-after-committed-records-is-recovered",
        test_torn_identity_after_committed_records_is_recovered);
    ADD_MINTING_TEST ("adoption-mints-every-unidentified-key",
        test_adoption_mints_every_unidentified_key);
    g_test_add ("/daemon/mailbox-identity-minting/"
        "adoption-of-whole-journal-mints-every-unidentified-key", Fixture,
        GINT_TO_POINTER (TRUE), fixture_set_up,
        test_adoption_mints_every_unidentified_key, fixture_tear_down);
    ADD_MINTING_TEST ("adoption-uses-seeded-inbox-id",
        test_adoption_uses_seeded_inbox_id);
    ADD_MINTING_TEST ("adoption-reaches-held-account",
        test_adoption_reaches_held_account);
    ADD_MINTING_TEST ("adoption-skips-ambiguous-inbox",
        test_adoption_skips_ambiguous_inbox);
    g_test_add ("/daemon/mailbox-identity-minting/"
        "adoption-of-whole-journal-skips-ambiguous-inbox", Fixture,
        GINT_TO_POINTER (TRUE), fixture_set_up,
        test_adoption_skips_ambiguous_inbox, fixture_tear_down);
    ADD_MINTING_TEST ("adoption-refuses-unusable-account",
        test_adoption_refuses_unusable_account);
    ADD_MINTING_TEST ("adoption-restart-does-not-read-journal",
        test_adoption_restart_does_not_read_journal);
    ADD_MINTING_TEST ("adoption-mints-scanned-keys-without-rereading",
        test_adoption_mints_scanned_keys_without_rereading);
    ADD_MINTING_TEST ("adoption-reads-only-records-after-the-rebuild",
        test_adoption_reads_only_records_after_the_rebuild);
    ADD_MINTING_TEST ("adoption-fails-at-scanned-undecodable-record",
        test_adoption_fails_at_scanned_undecodable_record);
    ADD_MINTING_TEST ("adoption-refuses-scanned-unusable-account",
        test_adoption_refuses_scanned_unusable_account);
    ADD_MINTING_TEST ("adoption-refuses-unattached-scan",
        test_adoption_refuses_unattached_scan);
    ADD_MINTING_TEST ("adoption-refuses-scan-of-another-rebuild",
        test_adoption_refuses_scan_of_another_rebuild);
    ADD_MINTING_TEST ("failed-identity-append-is-temporary",
        test_failed_identity_append_is_temporary);
    ADD_MINTING_TEST ("adoption-covers-derived-views",
        test_adoption_covers_derived_views);
    ADD_MINTING_TEST ("adoption-refuses-unusable-view",
        test_adoption_refuses_unusable_view);
    ADD_MINTING_TEST ("adoption-covers-view-of-held-account",
        test_adoption_covers_view_of_held_account);
    ADD_MINTING_TEST ("refresh-mints-pre-upgrade-configured-view",
        test_refresh_mints_pre_upgrade_configured_view);

    ADD_MINTING_TEST ("view-identity-applied-by-refresh",
        test_view_identity_applied_by_refresh);
    ADD_MINTING_TEST ("view-refresh-rollback-leaves-orphan-identity",
        test_view_refresh_rollback_leaves_orphan_identity);
    ADD_MINTING_TEST ("view-identity-append-failure-holds-refresh",
        test_view_identity_append_failure_holds_refresh);

    return g_test_run ();
}
