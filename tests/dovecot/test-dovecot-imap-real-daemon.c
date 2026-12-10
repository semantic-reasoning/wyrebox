#include "wyrebox-daemon-message-append-request.h"
#include "wyrebox-dovecot-daemon-client.h"
#include "wyrebox-mailbox-guid-text.h"
#include "wyrebox-schema-metadata-store.h"
#include "wyrebox-test-daemon.h"
#include "wyrebox-test-guid-relay.h"

#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>

#include <signal.h>
#include <string.h>
#include <sys/prctl.h>
#include <unistd.h>

#define MESON_TEST_SKIP 77
#define WYREBOX_LIST_SETTINGS \
        "mailbox_list_layout = wyrebox\nmail_path =\n" \
        "mail_attachment_detection_options =\n"
#define TEST_ACCOUNT "account-1"
#define OTHER_ACCOUNT "account-2"

typedef struct
{
    char *root;
    char *socket_path;
    char *plugin_dir;
    char *flag_update_counter_path;
    char *mailbox_select_counter_path;
    char *uid_map_counter_path;
    GSubprocess *daemon;
} ImapRealDaemonFixture;

typedef struct
{
    char *output;
    char *errors;
} ImapSession;

static void
imap_session_clear (ImapSession *session)
{
    g_clear_pointer (&session->output, g_free);
    g_clear_pointer (&session->errors, g_free);
}

/* *INDENT-OFF* */
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (ImapSession, imap_session_clear)
/* *INDENT-ON* */

static const char *
required_env (const char *name)
{
    const char *value = g_getenv (name);

    g_assert_nonnull (value);
    g_assert_cmpstr (value, !=, "");
    return value;
}

static void
write_file (const char *path, const char *contents)
{
    g_autoptr (GError) error = NULL;

    g_assert_true (g_file_set_contents (path, contents, -1, &error));
    g_assert_no_error (error);
}

static void
run_checked (const char *const *argv, GBytes *stdin_bytes)
{
    g_autoptr (GSubprocess) subprocess = NULL;
    g_autoptr (GBytes) stdout_bytes = NULL;
    g_autoptr (GBytes) stderr_bytes = NULL;
    g_autoptr (GError) error = NULL;
    GSubprocessFlags flags = G_SUBPROCESS_FLAGS_STDOUT_PIPE |
        G_SUBPROCESS_FLAGS_STDERR_PIPE;

    if (stdin_bytes != NULL)
        flags |= G_SUBPROCESS_FLAGS_STDIN_PIPE;

    subprocess = g_subprocess_newv (argv, flags, &error);
    g_assert_no_error (error);
    g_assert_true (g_subprocess_communicate (subprocess, stdin_bytes, NULL,
        &stdout_bytes, &stderr_bytes, &error));
    g_assert_no_error (error);
    if (!g_subprocess_get_if_exited (subprocess)
        || g_subprocess_get_exit_status (subprocess) != 0) {
        g_test_message ("%s failed: %.*s", argv[0],
            (int)g_bytes_get_size (stderr_bytes),
            (const char *)g_bytes_get_data (stderr_bytes, NULL));
        g_assert_not_reached ();
    }
}

static void
bootstrap_daemon_storage (const char *root, const char *socket_path,
    char **out_config_path)
{
    g_autofree char *journal_dir = g_build_filename (root, "journal", NULL);
    g_autofree char *object_dir = g_build_filename (root, "objects", NULL);
    g_autofree char *catalog_path = g_build_filename (root, "catalog.duckdb",
            NULL);
    g_autofree char *config_path = g_build_filename (root, "wyrebox.conf",
            NULL);
    g_autofree char *rules_path = g_build_filename (root, "views.dl", NULL);
    g_autofree char *run_dir = g_path_get_dirname (socket_path);
    g_autofree char *contents = NULL;
    g_autoptr (WyreboxSchemaMetadataStore) store = NULL;
    g_autoptr (GError) error = NULL;

    g_assert_cmpint (g_mkdir_with_parents (run_dir, 0750), ==, 0);
    g_assert_cmpint (g_mkdir_with_parents (journal_dir, 0750), ==, 0);
    g_assert_cmpint (g_mkdir_with_parents (object_dir, 0750), ==, 0);

    store = wyrebox_schema_metadata_store_new_duckdb (catalog_path, &error);
    g_assert_no_error (error);
    g_assert_true (wyrebox_schema_metadata_store_apply_migration_operation
            (store,
        WYREBOX_SCHEMA_METADATA_STORE_MIGRATION_OPERATION_LEGACY_BOOTSTRAP,
        0, 1, &error));
    g_assert_no_error (error);
    g_clear_object (&store);

    write_file (rules_path,
        ".decl participant(message_id: symbol, address: symbol)\n"
        ".decl show_in_virtual_folder(view_id: symbol, message_id: symbol)\n"
        "show_in_virtual_folder(\"projects\", message_id) :- "
        "participant(message_id, \"alice@example.test\").\n");
    contents = g_strdup_printf ("[daemon]\n" "socket_path=%s\n"
            "journal_root_dir=%s\n" "object_root_dir=%s\n" "catalog_path=%s\n"
            "\n[peer-account-binding:%u]\n" "accounts=account-1,account-2\n"
            "\n[wirelog]\n" "rules_path=%s\n"
            "\n[view:projects]\n" "imap_name=Projects\n" "scope=message\n",
            socket_path, journal_dir, object_dir, catalog_path,
            (unsigned int)getuid (), rules_path);
    write_file (config_path, contents);
    g_assert_cmpint (g_chmod (config_path, 0600), ==, 0);

    const char *argv[] = {
        required_env ("WYREBOXD_EXECUTABLE"),
        "--initialize-storage", "--config", config_path, NULL
    };
    run_checked (argv, NULL);

    *out_config_path = g_steal_pointer (&config_path);
}

static void
deliver_fixture_for (const char *socket_path, const char *account_id,
    const char *delivery_id, const char *eml_name)
{
    g_autofree char *eml_path = g_build_filename (required_env
                ("WYREBOX_EML_FIXTURE_DIR"), eml_name, NULL);
    g_autofree char *contents = NULL;
    gsize size = 0;
    g_autoptr (GBytes) message = NULL;
    g_autoptr (GError) error = NULL;
    const char *argv[] = {
        required_env ("WYREBOX_POSTFIX_PIPE_EXECUTABLE"),
        "--account-id", account_id,
        "--delivery-id", delivery_id,
        "--queue-id", "queue-1",
        "--sender", "sender@example.com",
        "--recipient", "alice@example.com",
        "--socket", socket_path,
        NULL
    };

    g_assert_true (g_file_get_contents (eml_path, &contents, &size, &error));
    g_assert_no_error (error);
    message = g_bytes_new_take (g_steal_pointer (&contents), size);
    run_checked (argv, message);
}

static void
deliver_fixture (const char *socket_path, const char *eml_name)
{
    deliver_fixture_for (socket_path, TEST_ACCOUNT, eml_name, eml_name);
}

static void
die_with_parent (gpointer user_data)
{
    (void)user_data;
    prctl (PR_SET_PDEATHSIG, SIGTERM);
}

static void
fixture_set_up (ImapRealDaemonFixture *fixture, gconstpointer user_data)
{
    g_autoptr (GError) error = NULL;
    g_autofree char *config_path = NULL;
    g_autofree char *plugin_link = NULL;
    g_autoptr (GSubprocessLauncher) launcher = NULL;

    (void)user_data;

    fixture->root = g_dir_make_tmp ("wyrebox-dovecot-imap-XXXXXX", &error);
    g_assert_no_error (error);
    fixture->socket_path = g_build_filename (fixture->root, "run",
            "wyrebox.sock", NULL);
    fixture->plugin_dir = g_build_filename (fixture->root, "plugins", NULL);
    fixture->flag_update_counter_path = g_build_filename (fixture->root,
            "flag-update-counter", NULL);
    fixture->mailbox_select_counter_path = g_build_filename (fixture->root,
            "mailbox-select-counter", NULL);
    fixture->uid_map_counter_path = g_build_filename (fixture->root,
            "uid-map-counter", NULL);
    write_file (fixture->flag_update_counter_path, "0");
    write_file (fixture->mailbox_select_counter_path, "0");
    write_file (fixture->uid_map_counter_path, "0");

    g_assert_cmpint (g_mkdir_with_parents (fixture->plugin_dir, 0750), ==, 0);
    plugin_link = g_build_filename (fixture->plugin_dir, "wyrebox_plugin.so",
            NULL);
    g_assert_cmpint (symlink (required_env ("WYREBOX_DOVECOT_PLUGIN"),
        plugin_link), ==, 0);

    bootstrap_daemon_storage (fixture->root, fixture->socket_path,
        &config_path);

    const char *argv[] = {
        required_env ("WYREBOXD_EXECUTABLE"), "--config", config_path, NULL
    };
    /* An aborted assertion must not leave wyreboxd holding the test's
     * output pipes open. */
    launcher = g_subprocess_launcher_new (G_SUBPROCESS_FLAGS_NONE);
    g_subprocess_launcher_setenv (launcher,
        "WYREBOX_TEST_FLAG_UPDATE_COUNTER_PATH",
        fixture->flag_update_counter_path, TRUE);
    g_subprocess_launcher_setenv (launcher,
        "WYREBOX_TEST_MAILBOX_SELECT_COUNTER_PATH",
        fixture->mailbox_select_counter_path, TRUE);
    g_subprocess_launcher_setenv (launcher,
        "WYREBOX_TEST_UID_MAP_COUNTER_PATH",
        fixture->uid_map_counter_path, TRUE);
    g_subprocess_launcher_set_child_setup (launcher, die_with_parent, NULL,
        NULL);
    fixture->daemon = g_subprocess_launcher_spawnv (launcher, argv, &error);
    g_assert_no_error (error);
    if (!wyrebox_test_wait_for_daemon_socket (fixture->daemon,
        fixture->socket_path, 0)) {
        wyrebox_test_fail_daemon_socket_wait (fixture->daemon, NULL, 0,
            "wyreboxd did not create its socket");
    }

    deliver_fixture (fixture->socket_path, "simple-crlf.eml");
}

static void
remove_tree (const char *path)
{
    g_autoptr (GDir) dir = g_dir_open (path, 0, NULL);
    const char *name;

    if (dir != NULL && !g_file_test (path, G_FILE_TEST_IS_SYMLINK)) {
        while ((name = g_dir_read_name (dir)) != NULL) {
            g_autofree char *child = g_build_filename (path, name, NULL);

            remove_tree (child);
        }
    }

    g_remove (path);
}

/*
 * Stops wyreboxd and fails the test unless it exited with status 0. This uses
 * g_test_fail() rather than an assertion so the fixture teardown still removes
 * the test root; wyreboxd inherits stderr, so a sanitizer report is already in
 * the test log.
 */
static void
stop_daemon (ImapRealDaemonFixture *fixture)
{
    if (fixture->daemon == NULL)
        return;

    g_subprocess_send_signal (fixture->daemon, SIGTERM);
    if (!wyrebox_test_wait_subprocess (fixture->daemon, 0)) {
        g_test_message ("waiting for wyreboxd timed out or failed");
        g_test_fail ();
    } else {
        (void)wyrebox_test_check_daemon_exited_cleanly (fixture->daemon, NULL,
            0);
    }
    g_clear_object (&fixture->daemon);
}

/* Respawns wyreboxd on the existing catalog. Do not re-bootstrap. */
static void
restart_daemon (ImapRealDaemonFixture *fixture)
{
    g_autofree char *config_path = g_build_filename (fixture->root,
            "wyrebox.conf", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (GSubprocessLauncher) launcher = NULL;
    const char *argv[] = {
        required_env ("WYREBOXD_EXECUTABLE"), "--config", config_path, NULL
    };

    stop_daemon (fixture);
    g_assert_false (g_test_failed ());

    launcher = g_subprocess_launcher_new (G_SUBPROCESS_FLAGS_NONE);
    g_subprocess_launcher_setenv (launcher,
        "WYREBOX_TEST_FLAG_UPDATE_COUNTER_PATH",
        fixture->flag_update_counter_path, TRUE);
    g_subprocess_launcher_setenv (launcher,
        "WYREBOX_TEST_MAILBOX_SELECT_COUNTER_PATH",
        fixture->mailbox_select_counter_path, TRUE);
    g_subprocess_launcher_setenv (launcher,
        "WYREBOX_TEST_UID_MAP_COUNTER_PATH",
        fixture->uid_map_counter_path, TRUE);
    g_subprocess_launcher_set_child_setup (launcher, die_with_parent, NULL,
        NULL);
    fixture->daemon = g_subprocess_launcher_spawnv (launcher, argv, &error);
    g_assert_no_error (error);
    if (!wyrebox_test_wait_for_daemon_socket (fixture->daemon,
        fixture->socket_path, 0)) {
        wyrebox_test_fail_daemon_socket_wait (fixture->daemon, NULL, 0,
            "wyreboxd did not create its socket");
    }
}

static void
fixture_tear_down (ImapRealDaemonFixture *fixture, gconstpointer user_data)
{
    (void)user_data;

    stop_daemon (fixture);

    if (g_getenv ("WYREBOX_KEEP_TEST_ROOT") == NULL)
        remove_tree (fixture->root);

    g_clear_pointer (&fixture->root, g_free);
    g_clear_pointer (&fixture->socket_path, g_free);
    g_clear_pointer (&fixture->plugin_dir, g_free);
    g_clear_pointer (&fixture->flag_update_counter_path, g_free);
    g_clear_pointer (&fixture->mailbox_select_counter_path, g_free);
    g_clear_pointer (&fixture->uid_map_counter_path, g_free);
}

static char *
write_dovecot_config (ImapRealDaemonFixture *fixture, const char *socket_path,
    const char *list_settings)
{
    g_autofree char *base_dir = g_build_filename (fixture->root, "dovecot-run",
            NULL);
    g_autofree char *state_dir = g_build_filename (fixture->root,
            "dovecot-state", NULL);
    g_autofree char *home_root = g_build_filename (fixture->root, "home",
            NULL);
    g_autofree char *contents = NULL;
    char *path = g_build_filename (fixture->root, "dovecot.conf", NULL);

    g_assert_cmpint (g_mkdir_with_parents (base_dir, 0750), ==, 0);
    g_assert_cmpint (g_mkdir_with_parents (state_dir, 0750), ==, 0);
    g_assert_cmpint (g_mkdir_with_parents (home_root, 0750), ==, 0);

    contents = g_strdup_printf ("dovecot_config_version = 2.4.2\n"
            "dovecot_storage_version = 2.4.2\n"
            "base_dir = %s\n"
            "state_dir = %s\n"
            "log_path = /dev/stderr\n"
            "ssl = no\n"
            "mail_home = %s/%%{user}\n"
            "mail_driver = wyrebox\n"
            "%s"
            "mail_plugin_dir = %s\n"
            "mail_plugins {\n"
            "  wyrebox = yes\n"
            "}\n"
            "namespace inbox {\n"
            "  inbox = yes\n"
            "  separator = /\n"
            "}\n"
            "import_environment {\n"
            "  WYREBOX_SOCKET = %s\n"
            "}\n", base_dir, state_dir, home_root, list_settings,
            fixture->plugin_dir, socket_path);
    write_file (path, contents);
    return path;
}

static void
run_imap_as (const char *config_path, const char *user, const char *commands,
    ImapSession *session)
{
    g_autoptr (GSubprocessLauncher) launcher = NULL;
    g_autoptr (GSubprocess) subprocess = NULL;
    g_autoptr (GError) error = NULL;
    const char *argv[] = {
        required_env ("DOVECOT_IMAP"), "-c", config_path, NULL
    };

    imap_session_clear (session);
    launcher = g_subprocess_launcher_new (G_SUBPROCESS_FLAGS_STDIN_PIPE |
            G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE);
    g_subprocess_launcher_setenv (launcher, "USER", user, TRUE);
    subprocess = g_subprocess_launcher_spawnv (launcher, argv, &error);
    g_assert_no_error (error);
    g_assert_true (g_subprocess_communicate_utf8 (subprocess, commands, NULL,
        &session->output, &session->errors, &error));
    g_assert_no_error (error);
    g_test_message ("imap stdout:\n%s", session->output);
    g_test_message ("imap stderr:\n%s", session->errors);
}

static void
run_imap (const char *config_path, const char *commands, ImapSession *session)
{
    run_imap_as (config_path, TEST_ACCOUNT, commands, session);
}

static guint
count_occurrences (const char *haystack, const char *needle)
{
    guint count = 0;

    for (const char *at = strstr (haystack, needle); at != NULL;
        at = strstr (at + 1, needle))
        count++;
    return count;
}

static void
test_list_shows_daemon_inbox (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_auto (ImapSession) session = { 0 };

    (void)user_data;

    config_path = write_dovecot_config (fixture, fixture->socket_path,
            WYREBOX_LIST_SETTINGS);
    run_imap (config_path, "a LIST \"\" \"*\"\r\nz LOGOUT\r\n", &session);

    g_assert_nonnull (strstr (session.output, "* PREAUTH"));
    g_assert_cmpuint (count_occurrences (session.output, "\"/\" INBOX\r\n"),
        ==, 1);
    g_assert_nonnull (strstr (session.output, "\r\na OK"));
    g_assert_nonnull (strstr (session.output, "\r\nz OK"));
}

static void
test_lsub_and_subscribe_are_model_a (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_auto (ImapSession) session = { 0 };

    (void)user_data;

    config_path = write_dovecot_config (fixture, fixture->socket_path,
            WYREBOX_LIST_SETTINGS);
    run_imap (config_path,
        "a LSUB \"\" \"*\"\r\n"
        "b LIST (SUBSCRIBED) \"\" \"*\"\r\n"
        "c SUBSCRIBE INBOX\r\n"
        "d UNSUBSCRIBE INBOX\r\n"
        "e LSUB \"\" \"*\"\r\n"
        "z LOGOUT\r\n", &session);

    g_assert_nonnull (strstr (session.output, "* PREAUTH"));
    g_assert_cmpuint (count_occurrences (session.output, "* LSUB"), >=, 2);
    g_assert_nonnull (strstr (session.output, "\"/\" INBOX\r\n"));
    g_assert_nonnull (strstr (session.output, "\\Subscribed"));
    g_assert_nonnull (strstr (session.output, "\r\na OK"));
    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
    g_assert_nonnull (strstr (session.output, "\r\nc OK"));
    g_assert_nonnull (strstr (session.output, "\r\nd OK"));
    g_assert_nonnull (strstr (session.output, "\r\ne OK"));
    g_assert_cmpuint (count_occurrences (session.output, "\"/\" INBOX\r\n"),
        >=, 2);
}

static void
test_list_special_use_skips_inbox_flag (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_auto (ImapSession) list_session = { 0 };
    g_auto (ImapSession) special_session = { 0 };

    (void)user_data;

    config_path = write_dovecot_config (fixture, fixture->socket_path,
            WYREBOX_LIST_SETTINGS);
    run_imap (config_path, "a LIST \"\" \"*\"\r\nz LOGOUT\r\n",
        &list_session);
    run_imap (config_path, "a LIST (SPECIAL-USE) \"\" \"*\"\r\nz LOGOUT\r\n",
        &special_session);

    g_assert_nonnull (strstr (list_session.output, "\"/\" INBOX\r\n"));
    g_assert_nonnull (strstr (list_session.output, "\r\na OK"));
    g_assert_null (strstr (special_session.output, "\"/\" INBOX\r\n"));
    g_assert_null (strstr (special_session.output, "* LIST"));
    g_assert_nonnull (strstr (special_session.output, "\r\na OK"));
}

static void
test_list_uses_configured_socket (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_autofree char *missing_socket = NULL;
    g_auto (ImapSession) session = { 0 };

    (void)user_data;

    missing_socket = g_build_filename (fixture->root, "run", "missing.sock",
            NULL);
    config_path = write_dovecot_config (fixture, missing_socket,
            WYREBOX_LIST_SETTINGS);
    run_imap (config_path, "a LIST \"\" \"*\"\r\nz LOGOUT\r\n", &session);

    g_assert_nonnull (strstr (session.output, "\r\na NO [UNAVAILABLE]"));
}

static void
test_storage_requires_wyrebox_layout (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_autofree char *list_settings = NULL;
    g_autofree char *mail_dir = NULL;
    g_auto (ImapSession) session = { 0 };

    (void)user_data;

    mail_dir = g_build_filename (fixture->root, "mail", NULL);
    list_settings = g_strdup_printf ("mailbox_list_layout = fs\n"
            "mail_path = %s\n", mail_dir);
    config_path = write_dovecot_config (fixture, fixture->socket_path,
            list_settings);
    run_imap (config_path, "a LIST \"\" \"*\"\r\nz LOGOUT\r\n", &session);

    g_assert_null (strstr (session.output, "\r\na OK"));
    g_assert_nonnull (strstr (session.errors,
        "requires mailbox_list_layout = wyrebox"));
}

static void
test_storage_refuses_attachment_flags (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_auto (ImapSession) session = { 0 };

    (void)user_data;

    config_path = write_dovecot_config (fixture, fixture->socket_path,
            "mailbox_list_layout = wyrebox\nmail_path =\n"
            "mail_attachment_detection_options = add-flags\n");
    run_imap (config_path, "a LIST \"\" \"*\"\r\nz LOGOUT\r\n", &session);

    g_assert_null (strstr (session.output, "\r\na OK"));
    g_assert_nonnull (strstr (session.errors,
        "requires mail_attachment_detection_options without add-flags"));
}

static char *
write_wyrebox_config (ImapRealDaemonFixture *fixture, const char *socket_path)
{
    return write_dovecot_config (fixture, socket_path,
               WYREBOX_LIST_SETTINGS);
}

static void
test_select_matches_daemon_state (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_autofree char *uidvalidity = NULL;
    g_autofree char *uidnext = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) daemon_state = { 0 };
    g_auto (ImapSession) session = { 0 };
    g_autoptr (GError) error = NULL;

    (void)user_data;

    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &daemon_state,
        &error));
    g_assert_no_error (error);
    g_assert_cmpuint (daemon_state.message_count, ==, 1);

    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "a SELECT INBOX\r\nz LOGOUT\r\n", &session);

    uidvalidity = g_strdup_printf ("[UIDVALIDITY %u]",
            daemon_state.uid_validity);
    uidnext = g_strdup_printf ("[UIDNEXT %u]", daemon_state.uid_next);
    g_assert_nonnull (strstr (session.output, "* 1 EXISTS\r\n"));
    g_assert_nonnull (strstr (session.output, uidvalidity));
    g_assert_nonnull (strstr (session.output, uidnext));
    g_assert_nonnull (strstr (session.output, "[UNSEEN 1]"));
    g_assert_nonnull (strstr (session.output, "\r\na OK [READ-WRITE]"));
}

static guint64
read_counter_file (const char *path)
{
    g_autofree char *contents = NULL;
    gsize length = 0;
    g_autoptr (GError) error = NULL;

    g_assert_true (g_file_get_contents (path, &contents, &length, &error));
    g_assert_no_error (error);
    if (length == 0)
        return 0;
    return g_ascii_strtoull (contents, NULL, 10);
}

static guint64
read_flag_update_counter (ImapRealDaemonFixture *fixture)
{
    return read_counter_file (fixture->flag_update_counter_path);
}

static void
reset_select_uid_map_counters (ImapRealDaemonFixture *fixture)
{
    write_file (fixture->mailbox_select_counter_path, "0");
    write_file (fixture->uid_map_counter_path, "0");
}

static void
test_select_costs_one_select_and_one_uid_map (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_auto (ImapSession) session = { 0 };

    (void)user_data;

    reset_select_uid_map_counters (fixture);
    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b FETCH 1 (FLAGS)\r\nz LOGOUT\r\n", &session);

    g_assert_nonnull (strstr (session.output, "\r\na OK [READ-WRITE]"));
    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
    g_assert_cmpuint (read_counter_file (fixture->mailbox_select_counter_path),
        ==, 1);
    g_assert_cmpuint (read_counter_file (fixture->uid_map_counter_path), ==,
        1);
}

static void
test_fast_sync_skips_daemon_refresh (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_auto (ImapSession) session = { 0 };
    guint64 select_before;
    guint64 uid_map_before;

    (void)user_data;

    reset_select_uid_map_counters (fixture);
    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    /* FETCH (FLAGS) uses MAILBOX_SYNC_FLAG_FAST when \Seen is unchanged. */
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b FETCH 1 (FLAGS)\r\n"
        "c FETCH 1 (FLAGS)\r\nz LOGOUT\r\n", &session);

    g_assert_nonnull (strstr (session.output, "\r\na OK [READ-WRITE]"));
    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
    g_assert_nonnull (strstr (session.output, "\r\nc OK"));
    select_before = read_counter_file (fixture->mailbox_select_counter_path);
    uid_map_before = read_counter_file (fixture->uid_map_counter_path);
    g_assert_cmpuint (select_before, ==, 1);
    g_assert_cmpuint (uid_map_before, ==, 1);
}

static gint
compare_strings (gconstpointer a, gconstpointer b)
{
    return g_strcmp0 (*(const char *const *)a, *(const char *const *)b);
}

static void
assert_flag_set (const char *const *actual, const char *const *expected)
{
    g_autoptr (GPtrArray) got = g_ptr_array_new ();
    g_autoptr (GPtrArray) wanted = g_ptr_array_new ();

    for (guint i = 0; actual[i] != NULL; i++)
        g_ptr_array_add (got, (gpointer)actual[i]);
    for (guint i = 0; expected[i] != NULL; i++)
        g_ptr_array_add (wanted, (gpointer)expected[i]);
    g_ptr_array_sort (got, compare_strings);
    g_ptr_array_sort (wanted, compare_strings);

    g_assert_cmpuint (got->len, ==, wanted->len);
    for (guint i = 0; i < got->len; i++) {
        g_assert_cmpstr (g_ptr_array_index (got, i), ==,
            g_ptr_array_index (wanted, i));
    }
}

/*
 * Compares the last FLAGS reported for message @seq as a set. Pipelined
 * commands may report flag changes before earlier tagged replies, and
 * \Recent depends on the session.
 */
static void
assert_fetch_flags (const char *output, guint seq,
    const char *const *expected)
{
    g_autofree char *pattern = NULL;
    g_autoptr (GRegex) regex = NULL;
    g_autoptr (GMatchInfo) match = NULL;
    g_autofree char *flags = NULL;
    g_auto (GStrv) tokens = NULL;
    g_autoptr (GPtrArray) actual = g_ptr_array_new ();

    pattern =
        g_strdup_printf ("^\\* %u FETCH \\([^\\r\\n]*?FLAGS \\(([^)]*)\\)",
            seq);
    regex = g_regex_new (pattern, G_REGEX_MULTILINE, 0, NULL);
    g_assert_nonnull (regex);
    g_assert_true (g_regex_match (regex, output, 0, &match));
    while (g_match_info_matches (match)) {
        g_free (flags);
        flags = g_match_info_fetch (match, 1);
        g_match_info_next (match, NULL);
    }
    tokens = g_strsplit (flags, " ", -1);

    for (guint i = 0; tokens[i] != NULL; i++) {
        if (tokens[i][0] != '\0' && g_strcmp0 (tokens[i], "\\Recent") != 0)
            g_ptr_array_add (actual, tokens[i]);
    }
    g_ptr_array_add (actual, NULL);
    assert_flag_set ((const char *const *)actual->pdata, expected);
}

static void
test_select_reflects_daemon_flags (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    const char *const system_flags[] = { "\\Seen", "\\Flagged", NULL };
    const char *const keywords[] = { "Project-X", NULL };
    const char *const expected[] = { "\\Seen", "\\Flagged", "Project-X", NULL };
    g_autofree char *config_path = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) daemon_state = { 0 };
    g_auto (ImapSession) session = { 0 };
    g_autoptr (GError) error = NULL;
    g_autofree char *flags_line = NULL;
    const char *flags_start;

    (void)user_data;

    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &daemon_state,
        &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_dovecot_daemon_client_update_flags
            (fixture->socket_path, TEST_ACCOUNT, daemon_state.mailbox_id,
        daemon_state.uid_validity, 1,
        WYREBOX_DAEMON_FLAG_KEYWORD_UPDATE_MODE_SET, system_flags, keywords,
        NULL, &error));
    g_assert_no_error (error);

    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "s STATUS INBOX (UNSEEN)\r\n"
        "a SELECT INBOX\r\n"
        "b UID FETCH 1 (FLAGS)\r\n"
        "c SEARCH UNSEEN\r\nz LOGOUT\r\n", &session);

    g_assert_nonnull (strstr (session.output, "* STATUS INBOX (UNSEEN 0)"));
    g_assert_null (strstr (session.output, "[UNSEEN "));
    flags_start = strstr (session.output, "* FLAGS (");
    g_assert_nonnull (flags_start);
    flags_line = g_strndup (flags_start, strcspn (flags_start, "\r\n"));
    g_assert_nonnull (strstr (flags_line, "Project-X"));
    assert_fetch_flags (session.output, 1, expected);
    g_assert_nonnull (strstr (session.output, "* SEARCH\r\n"));
    g_assert_nonnull (strstr (session.output, "\r\nc OK"));
}

/* Reads UID 1's flags straight from the daemon, bypassing Dovecot. */
static void
assert_daemon_flags (ImapRealDaemonFixture *fixture,
    const char *const *expected)
{
    g_auto (WyreboxDaemonMailboxSelectResult) daemon_state = { 0 };
    g_auto (WyreboxDovecotMailboxUidMapSnapshot) snapshot = { 0 };
    g_autoptr (GError) error = NULL;
    const WyreboxDovecotMailboxUidMapRow *row;

    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &daemon_state,
        &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_dovecot_daemon_client_load_uid_map
            (fixture->socket_path, TEST_ACCOUNT, daemon_state.mailbox_id,
        daemon_state.kind, daemon_state.uid_validity, &snapshot, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (snapshot.rows->len, ==, 1);
    row = g_ptr_array_index (snapshot.rows, 0);
    g_assert_cmpuint (row->uid, ==, 1);
    assert_flag_set ((const char *const *)row->flags, expected);
}

static void
test_store_updates_daemon_flags (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    const char *const expected[] = { "\\Flagged", "Project-X", "Todo", NULL };
    g_autofree char *config_path = NULL;
    g_auto (ImapSession) session = { 0 };

    (void)user_data;

    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b STORE 1 +FLAGS (\\Seen)\r\n"
        "c STORE 1 -FLAGS (\\Seen)\r\n"
        "d STORE 1 FLAGS (\\Seen \\Flagged Project-X)\r\n"
        "e UID STORE 1 +FLAGS (Todo)\r\n"
        "f STORE 1 -FLAGS (\\Seen)\r\n"
        "g FETCH 1 (UID FLAGS)\r\nz LOGOUT\r\n", &session);

    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
    g_assert_nonnull (strstr (session.output, "\r\nc OK"));
    g_assert_nonnull (strstr (session.output, "\r\nd OK"));
    g_assert_nonnull (strstr (session.output, "\r\ne OK"));
    g_assert_nonnull (strstr (session.output, "\r\nf OK"));
    g_assert_nonnull (strstr (session.output, "\r\ng OK"));
    assert_fetch_flags (session.output, 1, expected);
    assert_daemon_flags (fixture, expected);
}

static void
test_multi_uid_store_batches_daemon_round_trips (ImapRealDaemonFixture
    *fixture, gconstpointer user_data)
{
    const char *const expected[] = { "\\Flagged", NULL };
    g_autofree char *config_path = NULL;
    g_autofree char *script = NULL;
    g_auto (ImapSession) session = { 0 };
    guint64 before = 0;

    (void)user_data;

    deliver_fixture (fixture->socket_path, "html-message.eml");
    deliver_fixture (fixture->socket_path, "utf8-8bit-body.eml");
    write_file (fixture->flag_update_counter_path, "0");
    before = read_flag_update_counter (fixture);
    g_assert_cmpuint (before, ==, 0);

    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    script = g_strdup_printf ("a SELECT INBOX\r\n"
            "b STORE 1:3 +FLAGS (\\Flagged)\r\n"
            "c FETCH 1:3 (UID FLAGS)\r\nz LOGOUT\r\n");
    run_imap (config_path, script, &session);

    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
    g_assert_nonnull (strstr (session.output, "\r\nc OK"));
    assert_fetch_flags (session.output, 1, expected);
    assert_fetch_flags (session.output, 2, expected);
    assert_fetch_flags (session.output, 3, expected);
    /* One homogeneous SET batch, independent of the UID count. */
    g_assert_cmpuint (read_flag_update_counter (fixture), ==, 1);
}

static void
test_store_rejected_keyword_reverts (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    const char *const expected[] = { NULL };
    g_autofree char *config_path = NULL;
    g_auto (ImapSession) session = { 0 };

    (void)user_data;

    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b STORE 1 +FLAGS (bad%kw)\r\n"
        "c NOOP\r\n"
        "d FETCH 1 (UID FLAGS)\r\nz LOGOUT\r\n", &session);

    g_assert_nonnull (strstr (session.output, "\r\nb NO [CANNOT]"));
    g_assert_nonnull (strstr (session.output, "\r\nc OK"));
    assert_fetch_flags (session.output, 1, expected);
    assert_daemon_flags (fixture, expected);
}

static void
test_store_dollar_keywords_persist (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    const char *const expected[] = { "$Forwarded", "$Junk", NULL };
    g_autofree char *config_path = NULL;
    g_auto (ImapSession) first = { 0 };
    g_auto (ImapSession) reconnect = { 0 };
    g_auto (ImapSession) after_restart = { 0 };

    (void)user_data;

    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b STORE 1 +FLAGS ($Forwarded $Junk)\r\n"
        "c FETCH 1 (UID FLAGS)\r\nz LOGOUT\r\n", &first);
    g_assert_nonnull (strstr (first.output, "\r\nb OK"));
    assert_fetch_flags (first.output, 1, expected);
    assert_daemon_flags (fixture, expected);

    run_imap (config_path, "a SELECT INBOX\r\n"
        "b FETCH 1 (UID FLAGS)\r\nz LOGOUT\r\n", &reconnect);
    g_assert_nonnull (strstr (reconnect.output, "\r\nb OK"));
    assert_fetch_flags (reconnect.output, 1, expected);
    assert_daemon_flags (fixture, expected);

    restart_daemon (fixture);
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b FETCH 1 (UID FLAGS)\r\nz LOGOUT\r\n", &after_restart);
    g_assert_nonnull (strstr (after_restart.output, "\r\nb OK"));
    assert_fetch_flags (after_restart.output, 1, expected);
    assert_daemon_flags (fixture, expected);
}

static void
test_store_keyword_case_keeps_first_spelling (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    const char *const expected[] = { "Todo", NULL };
    const char *const lower[] = { "todo", NULL };
    g_autofree char *config_path = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) daemon_state = { 0 };
    g_auto (ImapSession) session = { 0 };
    g_autoptr (GError) error = NULL;

    (void)user_data;

    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b STORE 1 +FLAGS (Todo)\r\nz LOGOUT\r\n", &session);
    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
    assert_daemon_flags (fixture, expected);

    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &daemon_state,
        &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_dovecot_daemon_client_update_flags
            (fixture->socket_path, TEST_ACCOUNT, daemon_state.mailbox_id,
        daemon_state.uid_validity, 1,
        WYREBOX_DAEMON_FLAG_KEYWORD_UPDATE_MODE_SET, NULL, lower, NULL,
        &error));
    g_assert_no_error (error);
    assert_daemon_flags (fixture, expected);
}

static void
test_fetch_body_marks_seen (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    const char *const none[] = { NULL };
    const char *const seen[] = { "\\Seen", NULL };
    g_autofree char *config_path = NULL;
    g_auto (ImapSession) peek = { 0 };
    g_auto (ImapSession) fetch = { 0 };

    (void)user_data;

    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b FETCH 1 (BODY.PEEK[])\r\nz LOGOUT\r\n", &peek);
    g_assert_nonnull (strstr (peek.output, "\r\nb OK"));
    assert_daemon_flags (fixture, none);

    run_imap (config_path, "a SELECT INBOX\r\n"
        "b FETCH 1 (BODY[])\r\nz LOGOUT\r\n", &fetch);
    g_assert_nonnull (strstr (fetch.output, "\r\nb OK"));
    assert_fetch_flags (fetch.output, 1, seen);
    assert_daemon_flags (fixture, seen);
}

static void
test_examine_is_read_only (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    const char *const none[] = { NULL };
    g_autofree char *config_path = NULL;
    g_auto (ImapSession) session = { 0 };

    (void)user_data;

    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "a EXAMINE INBOX\r\n"
        "b FETCH 1 (BODY[])\r\n"
        "c STORE 1 +FLAGS (\\Flagged)\r\nz LOGOUT\r\n", &session);

    g_assert_nonnull (strstr (session.output, "\r\na OK [READ-ONLY]"));
    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
    g_assert_nonnull (strstr (session.output, "\r\nc OK Store ignored"));
    assert_daemon_flags (fixture, none);
}

static void
assert_daemon_inbox_counts (ImapRealDaemonFixture *fixture,
    guint32 message_count, guint32 uid_validity, guint32 uid_next)
{
    g_auto (WyreboxDaemonMailboxSelectResult) daemon_state = { 0 };
    g_autoptr (GError) error = NULL;

    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &daemon_state,
        &error));
    g_assert_no_error (error);
    g_assert_cmpuint (daemon_state.message_count, ==, message_count);
    g_assert_cmpuint (daemon_state.uid_validity, ==, uid_validity);
    g_assert_cmpuint (daemon_state.uid_next, ==, uid_next);
}

static void
test_expunge_hides_membership (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_autofree char *uidvalidity = NULL;
    g_autofree char *uidnext = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) before = { 0 };
    g_auto (ImapSession) session = { 0 };
    g_auto (ImapSession) again = { 0 };
    g_autoptr (GError) error = NULL;

    (void)user_data;

    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &before, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (before.message_count, ==, 1);
    uidvalidity = g_strdup_printf ("[UIDVALIDITY %u]", before.uid_validity);
    uidnext = g_strdup_printf ("[UIDNEXT %u]", before.uid_next);

    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b STORE 1 +FLAGS (\\Deleted)\r\n"
        "c EXPUNGE\r\nz LOGOUT\r\n", &session);

    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
    g_assert_nonnull (strstr (session.output, "* 1 EXPUNGE"));
    g_assert_nonnull (strstr (session.output, "\r\nc OK Expunge completed"));
    g_assert_null (strstr (session.output, "Expunge ignored"));
    assert_daemon_inbox_counts (fixture, 0, before.uid_validity,
        before.uid_next);

    run_imap (config_path, "a SELECT INBOX\r\n"
        "b UID EXPUNGE 1\r\nz LOGOUT\r\n", &again);
    g_assert_nonnull (strstr (again.output, "* 0 EXISTS\r\n"));
    g_assert_nonnull (strstr (again.output, uidvalidity));
    g_assert_nonnull (strstr (again.output, uidnext));
    g_assert_nonnull (strstr (again.output, "\r\nb OK Expunge completed"));
    g_assert_null (strstr (again.output, "* 1 EXPUNGE"));
    assert_daemon_inbox_counts (fixture, 0, before.uid_validity,
        before.uid_next);
}

static void
test_close_expunges_deleted (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) before = { 0 };
    g_auto (ImapSession) session = { 0 };
    g_auto (ImapSession) again = { 0 };
    g_autoptr (GError) error = NULL;

    (void)user_data;

    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &before, &error));
    g_assert_no_error (error);

    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b STORE 1 +FLAGS (\\Deleted)\r\n"
        "c CLOSE\r\nz LOGOUT\r\n", &session);

    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
    g_assert_nonnull (strstr (session.output, "\r\nc OK Close completed"));
    g_assert_null (strstr (session.output, "Closed without expunging"));
    assert_daemon_inbox_counts (fixture, 0, before.uid_validity,
        before.uid_next);

    run_imap (config_path, "a SELECT INBOX\r\nz LOGOUT\r\n", &again);
    g_assert_nonnull (strstr (again.output, "* 0 EXISTS\r\n"));
    g_assert_nonnull (strstr (again.output, "\r\na OK"));
}

static const char appended_message[] =
    "From: Alice <alice@example.test>\r\n"
    "To: Bob <bob@example.test>\r\n"
    "Subject: Appended\r\n"
    "Message-ID: <appended@example.test>\r\n"
    "\r\n"
    "Appended body.\r\n";

static const char appended_message_two[] =
    "From: Alice <alice@example.test>\r\n"
    "To: Bob <bob@example.test>\r\n"
    "Subject: Appended two\r\n"
    "Message-ID: <appended-two@example.test>\r\n"
    "\r\n"
    "Second appended body.\r\n";

static char *
append_script (const char *tag, const char *flag_suffix, const char *message)
{
    return g_strdup_printf ("%s APPEND INBOX%s {%zu+}\r\n%s\r\n", tag,
               flag_suffix != NULL ? flag_suffix : "", strlen (message),
               message);
}

static void
test_append_assigns_next_uid (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_autofree char *append = NULL;
    g_autofree char *script = NULL;
    g_autofree char *appenduid = NULL;
    g_autofree char *fetch = NULL;
    g_autofree char *literal_prefix = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) before = { 0 };
    g_auto (ImapSession) session = { 0 };
    g_auto (ImapSession) again = { 0 };
    g_autoptr (GError) error = NULL;
    const char *literal;

    (void)user_data;

    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &before, &error));
    g_assert_no_error (error);
    appenduid = g_strdup_printf ("[APPENDUID %u %u]", before.uid_validity,
            before.uid_next);
    append = append_script ("b", NULL, appended_message);
    script = g_strdup_printf ("a SELECT INBOX\r\n%sz LOGOUT\r\n", append);

    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, script, &session);
    g_assert_nonnull (strstr (session.output, appenduid));
    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
    assert_daemon_inbox_counts (fixture, before.message_count + 1,
        before.uid_validity, before.uid_next + 1);

    fetch = g_strdup_printf ("a SELECT INBOX\r\n"
            "b UID FETCH %u (BODY.PEEK[])\r\nz LOGOUT\r\n", before.uid_next);
    run_imap (config_path, fetch, &again);
    literal_prefix = g_strdup_printf ("* 2 FETCH (UID %u BODY[] {%"
            G_GSIZE_FORMAT "}\r\n", before.uid_next,
            strlen (appended_message));
    literal = strstr (again.output, literal_prefix);
    g_assert_nonnull (literal);
    literal += strlen (literal_prefix);
    g_assert_cmpmem (literal, strlen (appended_message), appended_message,
        strlen (appended_message));
    g_assert_nonnull (strstr (again.output, "\r\nb OK"));
}

static void
test_append_stores_flags (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    const char *const expected[] = { "\\Seen", "Project-X", NULL };
    g_autofree char *config_path = NULL;
    g_autofree char *append = NULL;
    g_autofree char *script = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) before = { 0 };
    g_auto (ImapSession) session = { 0 };
    g_auto (ImapSession) again = { 0 };
    g_autoptr (GError) error = NULL;

    (void)user_data;

    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &before, &error));
    g_assert_no_error (error);
    append = append_script ("b", " (\\Seen Project-X)", appended_message);
    script = g_strdup_printf ("a SELECT INBOX\r\n%sz LOGOUT\r\n", append);
    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, script, &session);
    g_assert_nonnull (strstr (session.output, "\r\nb OK"));

    run_imap (config_path, "a SELECT INBOX\r\n"
        "b FETCH 2 (FLAGS)\r\nz LOGOUT\r\n", &again);
    assert_fetch_flags (again.output, 2, expected);
    assert_daemon_inbox_counts (fixture, before.message_count + 1,
        before.uid_validity, before.uid_next + 1);
}

static void
test_multiappend_assigns_two_uids (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_autofree char *script = NULL;
    g_autofree char *appenduid = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) before = { 0 };
    g_auto (ImapSession) session = { 0 };
    g_autoptr (GError) error = NULL;

    (void)user_data;

    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &before, &error));
    g_assert_no_error (error);
    appenduid = g_strdup_printf ("[APPENDUID %u %u:%u]", before.uid_validity,
            before.uid_next, before.uid_next + 1);
    script = g_strdup_printf ("a SELECT INBOX\r\n"
            "b APPEND INBOX {%zu+}\r\n%s {%zu+}\r\n%s\r\n"
            "z LOGOUT\r\n", strlen (appended_message), appended_message,
            strlen (appended_message_two), appended_message_two);
    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, script, &session);
    g_assert_nonnull (strstr (session.output, appenduid));
    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
    assert_daemon_inbox_counts (fixture, before.message_count + 2,
        before.uid_validity, before.uid_next + 2);
}

static void
test_examine_append_is_refused (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_autofree char *append = NULL;
    g_autofree char *script = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) before = { 0 };
    g_auto (ImapSession) session = { 0 };
    g_autoptr (GError) error = NULL;

    (void)user_data;

    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &before, &error));
    g_assert_no_error (error);
    append = append_script ("b", NULL, appended_message);
    script = g_strdup_printf ("a EXAMINE INBOX\r\n%sz LOGOUT\r\n", append);
    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, script, &session);
    g_assert_nonnull (strstr (session.output, "\r\nb NO [NOPERM]"));
    assert_daemon_inbox_counts (fixture, before.message_count,
        before.uid_validity, before.uid_next);
}

static void
test_oversize_append_is_limited (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_autofree char *script = NULL;
    g_autoptr (GString) message = g_string_new ("Subject: big\r\n\r\n");
    g_auto (WyreboxDaemonMailboxSelectResult) before = { 0 };
    g_auto (ImapSession) session = { 0 };
    g_autoptr (GError) error = NULL;

    (void)user_data;

    g_string_set_size (message,
        WYREBOX_DAEMON_MESSAGE_APPEND_MAX_MESSAGE_BYTES + 1);
    memset (message->str + strlen ("Subject: big\r\n\r\n"), 'x',
        message->len - strlen ("Subject: big\r\n\r\n"));
    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &before, &error));
    g_assert_no_error (error);
    script = g_strdup_printf ("a SELECT INBOX\r\n"
            "b APPEND INBOX {%zu+}\r\n%s\r\n"
            "z LOGOUT\r\n", message->len, message->str);
    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, script, &session);
    g_assert_nonnull (strstr (session.output, "\r\nb NO [LIMIT]"));
    assert_daemon_inbox_counts (fixture, before.message_count,
        before.uid_validity, before.uid_next);
}

static char *
read_fixture_eml (const char *name, gsize *size_r)
{
    g_autofree char *path = g_build_filename (required_env
                ("WYREBOX_EML_FIXTURE_DIR"), name, NULL);
    g_autoptr (GError) error = NULL;
    char *contents = NULL;

    g_assert_true (g_file_get_contents (path, &contents, size_r, &error));
    g_assert_no_error (error);
    return contents;
}

static void
assert_peek_uid_bytes (const char *output, guint32 seq, guint32 uid,
    const char *bytes, gsize size)
{
    g_autofree char *prefix = NULL;
    const char *literal;

    prefix = g_strdup_printf ("* %u FETCH (UID %u BODY[] {%" G_GSIZE_FORMAT
            "}\r\n", seq, uid, size);
    literal = strstr (output, prefix);
    g_assert_nonnull (literal);
    literal += strlen (prefix);
    g_assert_cmpmem (literal, size, bytes, size);
}

static void
test_copy_assigns_next_uid (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_autofree char *copyuid = NULL;
    g_autofree char *fetch = NULL;
    g_autofree char *expected = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) before = { 0 };
    g_auto (ImapSession) session = { 0 };
    g_auto (ImapSession) again = { 0 };
    g_autoptr (GError) error = NULL;
    gsize expected_size = 0;

    (void)user_data;

    expected = read_fixture_eml ("simple-crlf.eml", &expected_size);
    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &before, &error));
    g_assert_no_error (error);
    copyuid = g_strdup_printf ("[COPYUID %u 1 %u]", before.uid_validity,
            before.uid_next);
    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b COPY 1 INBOX\r\nz LOGOUT\r\n", &session);
    g_assert_nonnull (strstr (session.output, copyuid));
    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
    assert_daemon_inbox_counts (fixture, before.message_count + 1,
        before.uid_validity, before.uid_next + 1);

    fetch = g_strdup_printf ("a SELECT INBOX\r\n"
            "b UID FETCH 1 (BODY.PEEK[])\r\n"
            "c UID FETCH %u (BODY.PEEK[])\r\nz LOGOUT\r\n", before.uid_next);
    run_imap (config_path, fetch, &again);
    assert_peek_uid_bytes (again.output, 1, 1, expected, expected_size);
    assert_peek_uid_bytes (again.output, 2, before.uid_next, expected,
        expected_size);
}

static void
test_copy_two_uids (ImapRealDaemonFixture *fixture, gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_autofree char *script = NULL;
    g_autofree char *copyuid = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) before = { 0 };
    g_auto (ImapSession) session = { 0 };
    g_autoptr (GError) error = NULL;

    (void)user_data;

    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &before, &error));
    g_assert_no_error (error);
    copyuid = g_strdup_printf ("[COPYUID %u 1:2 %u:%u]", before.uid_validity,
            before.uid_next + 1, before.uid_next + 2);
    script = g_strdup_printf ("a SELECT INBOX\r\n"
            "b APPEND INBOX {%zu+}\r\n%s\r\nz LOGOUT\r\n",
            strlen (appended_message), appended_message);
    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, script, &session);
    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b UID COPY 1:2 INBOX\r\nz LOGOUT\r\n", &session);
    g_assert_nonnull (strstr (session.output, copyuid));
    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
    assert_daemon_inbox_counts (fixture, before.message_count + 3,
        before.uid_validity, before.uid_next + 3);
}

static void
test_move_replaces_uid (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_autofree char *copyuid = NULL;
    g_autofree char *fetch = NULL;
    g_autofree char *expected = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) before = { 0 };
    g_auto (ImapSession) session = { 0 };
    g_auto (ImapSession) again = { 0 };
    g_autoptr (GError) error = NULL;
    gsize expected_size = 0;

    (void)user_data;

    expected = read_fixture_eml ("simple-crlf.eml", &expected_size);
    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &before, &error));
    g_assert_no_error (error);
    copyuid = g_strdup_printf ("* OK [COPYUID %u 1 %u]", before.uid_validity,
            before.uid_next);
    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b UID MOVE 1 INBOX\r\nz LOGOUT\r\n", &session);
    g_assert_nonnull (strstr (session.output, copyuid));
    g_assert_nonnull (strstr (session.output, "\r\nb OK Move completed"));
    assert_daemon_inbox_counts (fixture, before.message_count,
        before.uid_validity, before.uid_next + 1);

    fetch = g_strdup_printf ("a SELECT INBOX\r\n"
            "b UID FETCH %u (BODY.PEEK[])\r\nz LOGOUT\r\n", before.uid_next);
    run_imap (config_path, fetch, &again);
    g_assert_nonnull (strstr (again.output, "* 1 EXISTS\r\n"));
    assert_peek_uid_bytes (again.output, 1, before.uid_next, expected,
        expected_size);
    g_assert_null (strstr (again.output, "UID 1 "));
}

static void
enable_fail_copy_commit (const char *config_path, const char *socket_path)
{
    g_autofree char *config = NULL;
    g_autofree char *marker = NULL;
    g_autofree char *replacement = NULL;
    g_autoptr (GString) rewritten = g_string_new (NULL);
    g_autoptr (GError) error = NULL;
    char *at;

    g_assert_true (g_file_get_contents (config_path, &config, NULL, &error));
    g_assert_no_error (error);
    marker = g_strdup_printf ("WYREBOX_SOCKET = %s\n", socket_path);
    replacement = g_strdup_printf ("WYREBOX_SOCKET = %s\n"
            "  WYREBOX_DOVECOT_FAIL_COPY_COMMIT = "
            "%%{env:WYREBOX_DOVECOT_FAIL_COPY_COMMIT}\n", socket_path);
    at = strstr (config, marker);
    g_assert_nonnull (at);
    g_string_append_len (rewritten, config, at - config);
    g_string_append (rewritten, replacement);
    g_string_append (rewritten, at + strlen (marker));
    write_file (config_path, rewritten->str);
}

static void
test_failed_move_keeps_source (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) before = { 0 };
    g_auto (ImapSession) session = { 0 };
    g_auto (ImapSession) again = { 0 };
    g_autoptr (GError) error = NULL;

    (void)user_data;

    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &before, &error));
    g_assert_no_error (error);
    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    enable_fail_copy_commit (config_path, fixture->socket_path);
    g_setenv ("WYREBOX_DOVECOT_FAIL_COPY_COMMIT", "1", TRUE);
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b UID MOVE 1 INBOX\r\nz LOGOUT\r\n", &session);
    g_unsetenv ("WYREBOX_DOVECOT_FAIL_COPY_COMMIT");
    g_assert_nonnull (strstr (session.output, "\r\nb NO"));
    g_assert_null (strstr (session.output, "Move completed"));
    assert_daemon_inbox_counts (fixture, before.message_count,
        before.uid_validity, before.uid_next);
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b UID FETCH 1 (UID)\r\nz LOGOUT\r\n", &again);
    g_assert_nonnull (strstr (again.output, "UID 1"));
}

static void
test_move_to_virtual_keeps_source (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) before = { 0 };
    g_auto (ImapSession) session = { 0 };
    g_auto (ImapSession) again = { 0 };
    g_autoptr (GError) error = NULL;

    (void)user_data;

    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &before, &error));
    g_assert_no_error (error);
    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b UID MOVE 1 Projects\r\nz LOGOUT\r\n", &session);
    g_assert_nonnull (strstr (session.output, "\r\nb NO [NOPERM]"));
    assert_daemon_inbox_counts (fixture, before.message_count,
        before.uid_validity, before.uid_next);
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b UID FETCH 1 (UID)\r\nz LOGOUT\r\n", &again);
    g_assert_nonnull (strstr (again.output, "UID 1"));
    g_assert_nonnull (strstr (again.output, "\r\nb OK"));
}

static void
test_copy_from_virtual_source (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_autofree char *fetch = NULL;
    g_autofree char *expected = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) before = { 0 };
    g_auto (WyreboxDaemonMailboxSelectResult) projects = { 0 };
    g_auto (ImapSession) session = { 0 };
    g_auto (ImapSession) again = { 0 };
    g_autoptr (GError) error = NULL;
    gsize expected_size = 0;

    (void)user_data;

    expected = read_fixture_eml ("simple-crlf.eml", &expected_size);
    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &before, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "Projects", &projects,
        &error));
    g_assert_no_error (error);
    g_assert_cmpuint (projects.message_count, ==, 1);
    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "a SELECT Projects\r\n"
        "b COPY 1 INBOX\r\nz LOGOUT\r\n", &session);
    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
    assert_daemon_inbox_counts (fixture, before.message_count + 1,
        before.uid_validity, before.uid_next + 1);
    fetch = g_strdup_printf ("a SELECT INBOX\r\n"
            "b UID FETCH %u (BODY.PEEK[])\r\n"
            "c SELECT Projects\r\nz LOGOUT\r\n", before.uid_next);
    run_imap (config_path, fetch, &again);
    assert_peek_uid_bytes (again.output, 2, before.uid_next, expected,
        expected_size);
    g_assert_nonnull (strstr (again.output, "* 1 EXISTS\r\n"));
}

static void
test_virtual_writes_are_refused (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) inbox = { 0 };
    g_auto (WyreboxDaemonMailboxSelectResult) projects = { 0 };
    g_auto (ImapSession) to_projects = { 0 };
    g_auto (ImapSession) move_source = { 0 };
    g_auto (ImapSession) expunge = { 0 };
    g_autoptr (GError) error = NULL;

    (void)user_data;

    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &inbox, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "Projects", &projects,
        &error));
    g_assert_no_error (error);
    g_assert_cmpuint (projects.message_count, ==, 1);
    config_path = write_wyrebox_config (fixture, fixture->socket_path);

    run_imap (config_path, "a SELECT INBOX\r\n"
        "b COPY 1 Projects\r\nz LOGOUT\r\n", &to_projects);
    g_assert_nonnull (strstr (to_projects.output, "\r\nb NO [NOPERM]"));

    run_imap (config_path, "a SELECT Projects\r\n"
        "b UID MOVE 1 INBOX\r\nz LOGOUT\r\n", &move_source);
    g_assert_nonnull (strstr (move_source.output, "\r\nb NO [NOPERM]"));

    run_imap (config_path, "a SELECT Projects\r\n"
        "b UID EXPUNGE 1\r\nz LOGOUT\r\n", &expunge);
    /* imap_expunge() returns before the storage when the box is read-only. */
    g_assert_nonnull (strstr (expunge.output, "\r\nb OK Expunge completed"));
    g_assert_null (strstr (expunge.output, "* 1 EXPUNGE"));

    assert_daemon_inbox_counts (fixture, inbox.message_count,
        inbox.uid_validity, inbox.uid_next);
    g_assert_true (wyrebox_dovecot_daemon_client_select_mailbox
            (fixture->socket_path, TEST_ACCOUNT, "Projects", &projects,
        &error));
    g_assert_no_error (error);
    g_assert_cmpuint (projects.message_count, ==, 1);
}

static void
test_fresh_delivery_is_unseen (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    const char *const expected[] = { NULL };
    g_autofree char *config_path = NULL;
    g_auto (ImapSession) session = { 0 };

    (void)user_data;

    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "s STATUS INBOX (UNSEEN)\r\n"
        "a SELECT INBOX\r\n"
        "b UID FETCH 1 (FLAGS)\r\n"
        "c SEARCH UNSEEN\r\nz LOGOUT\r\n", &session);

    g_assert_nonnull (strstr (session.output, "* STATUS INBOX (UNSEEN 1)"));
    assert_fetch_flags (session.output, 1, expected);
    g_assert_nonnull (strstr (session.output, "* SEARCH 1\r\n"));
    g_assert_nonnull (strstr (session.output, "\r\nc OK"));
}

static void
test_status_matches_daemon_state (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_autofree char *expected = NULL;
    g_auto (WyreboxDaemonMailboxSelectResult) daemon_state = { 0 };
    g_auto (ImapSession) session = { 0 };
    g_autoptr (GError) error = NULL;

    (void)user_data;

    g_assert_true (wyrebox_dovecot_daemon_client_get_mailbox_status
            (fixture->socket_path, TEST_ACCOUNT, "INBOX", &daemon_state,
        &error));
    g_assert_no_error (error);

    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path,
        "a STATUS INBOX (MESSAGES UIDNEXT UIDVALIDITY)\r\nz LOGOUT\r\n",
        &session);

    expected = g_strdup_printf ("* STATUS INBOX (MESSAGES %u UIDNEXT %u "
            "UIDVALIDITY %u)\r\n", daemon_state.message_count,
            daemon_state.uid_next, daemon_state.uid_validity);
    g_assert_nonnull (strstr (session.output, expected));
    g_assert_nonnull (strstr (session.output, "\r\na OK"));
}

static void
test_fetch_returns_original_bytes (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_autofree char *eml_path = NULL;
    g_autofree char *expected = NULL;
    g_autofree char *literal_prefix = NULL;
    g_auto (ImapSession) session = { 0 };
    g_autoptr (GError) error = NULL;
    const char *literal;
    gsize expected_size = 0;

    (void)user_data;

    eml_path = g_build_filename (required_env ("WYREBOX_EML_FIXTURE_DIR"),
            "simple-crlf.eml", NULL);
    g_assert_true (g_file_get_contents (eml_path, &expected, &expected_size,
        &error));
    g_assert_no_error (error);

    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b UID FETCH 1 (BODY.PEEK[])\r\nz LOGOUT\r\n", &session);

    literal_prefix = g_strdup_printf ("* 1 FETCH (UID 1 BODY[] {%"
            G_GSIZE_FORMAT "}\r\n", expected_size);
    literal = strstr (session.output, literal_prefix);
    g_assert_nonnull (literal);
    literal += strlen (literal_prefix);
    g_assert_cmpuint (strlen (literal), >=, expected_size);
    g_assert_cmpmem (literal, expected_size, expected, expected_size);
    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
}

static void
test_select_missing_mailbox_is_nonexistent (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_auto (ImapSession) session = { 0 };

    (void)user_data;

    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "a SELECT Missing\r\nz LOGOUT\r\n", &session);

    g_assert_nonnull (strstr (session.output, "\r\na NO [NONEXISTENT]"));
}

static void
test_select_reports_unavailable_daemon (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_auto (ImapSession) session = { 0 };

    (void)user_data;

    stop_daemon (fixture);
    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap (config_path, "a SELECT INBOX\r\nz LOGOUT\r\n", &session);

    g_assert_nonnull (strstr (session.output, "\r\na NO [UNAVAILABLE]"));
    g_assert_nonnull (strstr (session.output, "\r\nz OK"));
}

/*
 * Returns the mailbox GUID wyreboxd reports for @mailbox, in the 32 lowercase
 * hex digits Dovecot prints for X-GUID.
 */
static char *
daemon_guid_hex (ImapRealDaemonFixture *fixture, const char *account_id,
    const char *mailbox)
{
    g_auto (WyreboxDaemonMailboxSelectResult) status = { 0 };
    g_autoptr (GError) error = NULL;
    g_auto (GStrv) parts = NULL;

    g_assert_true (wyrebox_dovecot_daemon_client_get_mailbox_status
            (fixture->socket_path, account_id, mailbox, &status, &error));
    g_assert_no_error (error);
    g_assert_true (wyrebox_mailbox_guid_text_is_valid (status.mailbox_guid));
    parts = g_strsplit (status.mailbox_guid, "-", -1);
    return g_strjoinv (NULL, parts);
}

/* Returns the X-GUID of the first "* STATUS @mailbox (...)" response. */
static char *
imap_x_guid (const char *output, const char *mailbox)
{
    g_autofree char *prefix = g_strdup_printf ("* STATUS %s (", mailbox);
    const char *line = strstr (output, prefix);
    const char *end;
    const char *guid;

    g_assert_nonnull (line);
    end = strstr (line, "\r\n");
    g_assert_nonnull (end);
    guid = g_strstr_len (line, end - line, "X-GUID ");
    g_assert_nonnull (guid);
    guid += strlen ("X-GUID ");
    g_assert_cmpint (end - guid, >=, 32);
    for (guint i = 0; i < 32; i++)
        g_assert_true (g_ascii_isxdigit (guid[i]));
    return g_strndup (guid, 32);
}

static void
test_status_x_guid_is_daemon_guid (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_autofree char *inbox_guid = NULL;
    g_autofree char *projects_guid = NULL;
    g_autofree char *unopened = NULL;
    g_autofree char *opened = NULL;
    g_autofree char *listed = NULL;
    g_autofree char *listed_projects = NULL;
    g_autofree char *view_status = NULL;
    g_auto (ImapSession) status = { 0 };
    g_auto (ImapSession) selected = { 0 };
    g_auto (ImapSession) list = { 0 };
    g_auto (ImapSession) missing = { 0 };

    (void)user_data;

    inbox_guid = daemon_guid_hex (fixture, TEST_ACCOUNT, "INBOX");
    projects_guid = daemon_guid_hex (fixture, TEST_ACCOUNT, "Projects");
    g_assert_cmpstr (inbox_guid, !=, projects_guid);
    config_path = write_wyrebox_config (fixture, fixture->socket_path);

    /* STATUS with only X-GUID asks for the GUID without opening. */
    run_imap (config_path, "a STATUS INBOX (X-GUID)\r\n"
        "b STATUS Projects (X-GUID)\r\nz LOGOUT\r\n", &status);
    g_assert_nonnull (strstr (status.output, "\r\na OK"));
    g_assert_nonnull (strstr (status.output, "\r\nb OK"));
    unopened = imap_x_guid (status.output, "INBOX");
    g_assert_cmpstr (unopened, ==, inbox_guid);
    view_status = imap_x_guid (status.output, "Projects");
    g_assert_cmpstr (view_status, ==, projects_guid);

    /* STATUS of the selected mailbox uses the open mailbox. */
    run_imap (config_path, "a SELECT INBOX\r\n"
        "b STATUS INBOX (MESSAGES X-GUID)\r\nz LOGOUT\r\n", &selected);
    g_assert_nonnull (strstr (selected.output, "\r\nb OK"));
    opened = imap_x_guid (selected.output, "INBOX");
    g_assert_cmpstr (opened, ==, inbox_guid);

    run_imap (config_path, "a LIST \"\" \"*\" RETURN (STATUS (X-GUID))\r\n"
        "z LOGOUT\r\n", &list);
    g_assert_nonnull (strstr (list.output, "\r\na OK"));
    listed = imap_x_guid (list.output, "INBOX");
    g_assert_cmpstr (listed, ==, inbox_guid);
    listed_projects = imap_x_guid (list.output, "Projects");
    g_assert_cmpstr (listed_projects, ==, projects_guid);

    /* A name the daemon does not know gets no GUID. */
    run_imap (config_path, "a STATUS Missing (X-GUID)\r\nz LOGOUT\r\n",
        &missing);
    g_assert_nonnull (strstr (missing.output, "\r\na NO [NONEXISTENT]"));
    g_assert_null (strstr (missing.output, "* STATUS Missing"));
}

static void
test_two_accounts_inbox_guids_differ (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_autofree char *first = NULL;
    g_autofree char *second = NULL;
    g_autofree char *first_daemon = NULL;
    g_autofree char *second_daemon = NULL;
    g_auto (ImapSession) first_session = { 0 };
    g_auto (ImapSession) second_session = { 0 };

    (void)user_data;

    deliver_fixture_for (fixture->socket_path, OTHER_ACCOUNT,
        "account-2-simple-crlf.eml", "simple-crlf.eml");
    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    run_imap_as (config_path, TEST_ACCOUNT,
        "a STATUS INBOX (X-GUID)\r\nz LOGOUT\r\n", &first_session);
    run_imap_as (config_path, OTHER_ACCOUNT,
        "a STATUS INBOX (X-GUID)\r\nz LOGOUT\r\n", &second_session);

    first = imap_x_guid (first_session.output, "INBOX");
    second = imap_x_guid (second_session.output, "INBOX");
    first_daemon = daemon_guid_hex (fixture, TEST_ACCOUNT, "INBOX");
    second_daemon = daemon_guid_hex (fixture, OTHER_ACCOUNT, "INBOX");
    g_assert_cmpstr (first, ==, first_daemon);
    g_assert_cmpstr (second, ==, second_daemon);
    g_assert_cmpstr (first, !=, second);
}

/* Reads the X-GUIDs of INBOX and Projects in one new imap session. */
static void
read_x_guids (const char *config_path, char **inbox_r, char **projects_r)
{
    g_auto (ImapSession) session = { 0 };

    run_imap (config_path, "a STATUS INBOX (X-GUID)\r\n"
        "b STATUS Projects (X-GUID)\r\nz LOGOUT\r\n", &session);
    g_assert_nonnull (strstr (session.output, "\r\na OK"));
    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
    *inbox_r = imap_x_guid (session.output, "INBOX");
    *projects_r = imap_x_guid (session.output, "Projects");
}

static void
assert_x_guids (const char *config_path, const char *inbox,
    const char *projects)
{
    g_autofree char *inbox_now = NULL;
    g_autofree char *projects_now = NULL;

    read_x_guids (config_path, &inbox_now, &projects_now);
    g_assert_cmpstr (inbox_now, ==, inbox);
    g_assert_cmpstr (projects_now, ==, projects);
}

static void
test_guid_stable_across_sessions_restart_and_replay (
    ImapRealDaemonFixture *fixture, gconstpointer user_data)
{
    g_autofree char *config_path = NULL;
    g_autofree char *inbox = NULL;
    g_autofree char *projects = NULL;
    g_autofree char *inbox_daemon = NULL;
    g_autofree char *catalog_path = g_build_filename (fixture->root,
            "catalog.duckdb", NULL);
    g_autofree char *catalog_wal_path = g_build_filename (fixture->root,
            "catalog.duckdb.wal", NULL);

    (void)user_data;

    config_path = write_wyrebox_config (fixture, fixture->socket_path);
    read_x_guids (config_path, &inbox, &projects);
    inbox_daemon = daemon_guid_hex (fixture, TEST_ACCOUNT, "INBOX");
    g_assert_cmpstr (inbox, ==, inbox_daemon);
    g_assert_cmpstr (inbox, !=, projects);

    /* A second session. */
    assert_x_guids (config_path, inbox, projects);

    /* A daemon restart on the same catalog. */
    restart_daemon (fixture);
    assert_x_guids (config_path, inbox, projects);

    /* A catalog rebuilt from the journal. */
    stop_daemon (fixture);
    g_assert_false (g_test_failed ());
    g_assert_cmpint (g_remove (catalog_path), ==, 0);
    (void)g_remove (catalog_wal_path);
    restart_daemon (fixture);
    assert_x_guids (config_path, inbox, projects);
}

/*
 * Runs a scripted session through a relay that rewrites every SELECT and
 * STATUS response GUID to @mailbox_guid.
 */
static void
run_imap_with_daemon_guid_settings (ImapRealDaemonFixture *fixture,
    const char *mailbox_guid, const char *list_settings, const char *commands,
    ImapSession *session)
{
    g_autofree char *relay_path = g_build_filename (fixture->root, "run",
            "guid-relay.sock", NULL);
    g_autofree char *config_path = NULL;
    g_autoptr (WyreboxTestGuidRelay) relay = NULL;

    relay = wyrebox_test_guid_relay_new (relay_path, fixture->socket_path,
            mailbox_guid);
    config_path = write_dovecot_config (fixture, relay_path, list_settings);
    run_imap (config_path, commands, session);

    /* A GUID failure must be an IMAP error, never an imap process abort. */
    g_assert_null (strstr (session->errors, "Panic"));
    g_assert_null (strstr (session->errors, "assertion failed"));
    g_assert_nonnull (strstr (session->output, "\r\nz OK"));
}

static void
run_imap_with_daemon_guid (ImapRealDaemonFixture *fixture,
    const char *mailbox_guid, const char *commands, ImapSession *session)
{
    run_imap_with_daemon_guid_settings (fixture, mailbox_guid,
        WYREBOX_LIST_SETTINGS, commands, session);
}

/*
 * A daemon that predates mailbox identities reports an empty GUID. Only
 * requests for the mailbox GUID fail, temporarily; ordinary IMAP keeps
 * working. The command list is recorded in core-daemon-api.md.
 */
static void
test_empty_daemon_guid_fails_only_guid_requests (
    ImapRealDaemonFixture *fixture, gconstpointer user_data)
{
    g_autofree char *append = append_script ("i", NULL, appended_message);
    g_autofree char *commands = NULL;
    g_auto (ImapSession) session = { 0 };

    (void)user_data;

    commands = g_strconcat ("a LIST \"\" \"*\"\r\n"
            "b STATUS INBOX (MESSAGES UIDNEXT)\r\n"
            "c STATUS INBOX (X-GUID)\r\n"
            "d LIST \"\" \"*\" RETURN (STATUS (MESSAGES X-GUID))\r\n"
            "e SELECT INBOX\r\n"
            "f FETCH 1 (FLAGS BODY.PEEK[HEADER.FIELDS (SUBJECT)])\r\n"
            "g STORE 1 +FLAGS (\\Flagged)\r\n"
            "h COPY 1 INBOX\r\n", append,
            "j SEARCH ALL\r\n"
            "k STORE 2 +FLAGS (\\Deleted)\r\n"
            "l EXPUNGE\r\n"
            "m STATUS INBOX (X-GUID)\r\n"
            "z LOGOUT\r\n", NULL);
    run_imap_with_daemon_guid (fixture, "", commands, &session);

    g_assert_nonnull (strstr (session.output, "\r\na OK"));
    g_assert_nonnull (strstr (session.output, "\r\nb OK"));
    g_assert_nonnull (strstr (session.output, "\r\nc NO [UNAVAILABLE]"));
    /* LIST-STATUS lists every mailbox but omits STATUS where X-GUID failed;
     * the one STATUS line is the reply to b. */
    g_assert_nonnull (strstr (session.output, "\r\nd OK"));
    g_assert_cmpuint (count_occurrences (session.output, "\"/\" INBOX\r\n"),
        ==, 2);
    g_assert_cmpuint (count_occurrences (session.output, "* STATUS "), ==, 1);
    g_assert_null (strstr (session.output, "X-GUID "));
    g_assert_nonnull (strstr (session.output, "\r\ne OK"));
    g_assert_nonnull (strstr (session.output, "\r\nf OK"));
    g_assert_nonnull (strstr (session.output, "\r\ng OK"));
    g_assert_nonnull (strstr (session.output, "\r\nh OK"));
    g_assert_nonnull (strstr (session.output, "\r\ni OK"));
    g_assert_nonnull (strstr (session.output, "\r\nj OK"));
    g_assert_nonnull (strstr (session.output, "\r\nk OK"));
    g_assert_nonnull (strstr (session.output, "\r\nl OK"));
    g_assert_nonnull (strstr (session.output, "\r\nm NO [UNAVAILABLE]"));
}

/*
 * The empty GUID is a deployment condition of the daemon, not of a mailbox:
 * the "upgrade wyreboxd" error is logged once per mail storage while every
 * GUID request still fails. imap_metadata lets GETMETADATA reach the GUID.
 */
static void
test_empty_daemon_guid_logs_once (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    const char *const failing[] = { "a", "b", "c", "d", "e", "h" };
    g_auto (ImapSession) session = { 0 };

    (void)user_data;

    run_imap_with_daemon_guid_settings (fixture, "",
        WYREBOX_LIST_SETTINGS "imap_metadata = yes\n",
        "a STATUS INBOX (X-GUID)\r\n"
        "b STATUS Projects (X-GUID)\r\n"
        "c STATUS INBOX (X-GUID)\r\n"
        "d GETMETADATA INBOX /private/comment\r\n"
        "e GETMETADATA Projects /private/comment\r\n"
        "f LIST \"\" \"*\" RETURN (STATUS (X-GUID))\r\n"
        "g SELECT INBOX\r\n"
        "h STATUS INBOX (X-GUID)\r\n"
        "i STATUS Projects (MESSAGES)\r\n"
        "j FETCH 1 (FLAGS)\r\n"
        "z LOGOUT\r\n", &session);

    for (gsize i = 0; i < G_N_ELEMENTS (failing); i++) {
        g_autofree char *tagline = g_strdup_printf ("\r\n%s NO [UNAVAILABLE]",
                failing[i]);

        g_assert_nonnull (strstr (session.output, tagline));
    }
    g_assert_nonnull (strstr (session.output, "\r\nf OK"));
    g_assert_nonnull (strstr (session.output, "\r\ng OK"));
    g_assert_nonnull (strstr (session.output, "\r\ni OK"));
    g_assert_nonnull (strstr (session.output, "\r\nj OK"));
    g_assert_null (strstr (session.output, "X-GUID "));
    g_assert_cmpuint (count_occurrences (session.errors, "upgrade wyreboxd"),
        ==, 1);
}

/*
 * A GUID that is not canonical UUIDv7 text is a temporary server error. Each
 * request that needs the GUID logs the offending value.
 */
static void
test_invalid_daemon_guid_is_server_error (ImapRealDaemonFixture *fixture,
    gconstpointer user_data)
{
    const char *const invalid[] = {
        /* Dovecot's own parser would accept each of these. */
        "01890A5D-AC96-774B-BCCE-B302099A8057",
        "01890a5dac96774bbcceb302099a8057",
        "{01890a5d-ac96-774b-bcce-b302099a8057}",
        /* Version 4 and the nil UUID. */
        "01890a5d-ac96-474b-bcce-b302099a8057",
        "00000000-0000-0000-0000-000000000000",
        "not-a-guid",
    };

    (void)user_data;

    for (gsize i = 0; i < G_N_ELEMENTS (invalid); i++) {
        g_autofree char *logged = g_strdup_printf ("WyreBox daemon reported "
                "an invalid mailbox GUID: %s\n", invalid[i]);
        g_auto (ImapSession) session = { 0 };

        run_imap_with_daemon_guid (fixture, invalid[i],
            "a STATUS INBOX (X-GUID)\r\n"
            "b SELECT INBOX\r\n"
            "c STATUS INBOX (MESSAGES X-GUID)\r\nz LOGOUT\r\n", &session);
        g_assert_nonnull (strstr (session.output, "\r\na NO [SERVERBUG]"));
        g_assert_nonnull (strstr (session.output, "\r\nb OK"));
        g_assert_nonnull (strstr (session.output, "\r\nc NO [SERVERBUG]"));
        g_assert_null (strstr (session.output, "X-GUID "));
        g_assert_cmpuint (count_occurrences (session.errors, logged), ==, 2);
    }
}

static gboolean
should_skip (void)
{
    const char *plugin = g_getenv ("WYREBOX_DOVECOT_PLUGIN");
    const char *imap = g_getenv ("DOVECOT_IMAP");

    if (plugin == NULL || plugin[0] == '\0'
        || !g_file_test (plugin, G_FILE_TEST_IS_REGULAR)) {
        g_print ("skipping: WyreBox Dovecot plugin was not built\n");
        return TRUE;
    }
    if (imap == NULL || imap[0] == '\0'
        || !g_file_test (imap, G_FILE_TEST_IS_EXECUTABLE)) {
        g_print ("skipping: Dovecot imap binary is not installed\n");
        return TRUE;
    }
    if (geteuid () == 0) {
        g_print ("skipping: Dovecot imap refuses to run as root without "
            "mail_uid\n");
        return TRUE;
    }

    return FALSE;
}

int
main (int argc, char **argv)
{
    if (should_skip ())
        return MESON_TEST_SKIP;

    g_test_init (&argc, &argv, NULL);

    g_test_add ("/dovecot/imap/list-shows-daemon-inbox",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_list_shows_daemon_inbox, fixture_tear_down);
    g_test_add ("/dovecot/imap/lsub-and-subscribe-are-model-a",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_lsub_and_subscribe_are_model_a, fixture_tear_down);
    g_test_add ("/dovecot/imap/list-special-use-skips-inbox-flag",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_list_special_use_skips_inbox_flag, fixture_tear_down);
    g_test_add ("/dovecot/imap/list-uses-configured-socket",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_list_uses_configured_socket, fixture_tear_down);
    g_test_add ("/dovecot/imap/storage-requires-wyrebox-layout",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_storage_requires_wyrebox_layout, fixture_tear_down);
    g_test_add ("/dovecot/imap/storage-refuses-attachment-flags",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_storage_refuses_attachment_flags, fixture_tear_down);
    g_test_add ("/dovecot/imap/select-matches-daemon-state",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_select_matches_daemon_state, fixture_tear_down);
    g_test_add ("/dovecot/imap/select-costs-one-select-and-one-uid-map",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_select_costs_one_select_and_one_uid_map, fixture_tear_down);
    g_test_add ("/dovecot/imap/fast-sync-skips-daemon-refresh",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_fast_sync_skips_daemon_refresh, fixture_tear_down);
    g_test_add ("/dovecot/imap/select-reflects-daemon-flags",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_select_reflects_daemon_flags, fixture_tear_down);
    g_test_add ("/dovecot/imap/fresh-delivery-is-unseen",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_fresh_delivery_is_unseen, fixture_tear_down);
    g_test_add ("/dovecot/imap/store-updates-daemon-flags",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_store_updates_daemon_flags, fixture_tear_down);
    g_test_add ("/dovecot/imap/multi-uid-store-batches-daemon-round-trips",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_multi_uid_store_batches_daemon_round_trips, fixture_tear_down);
    g_test_add ("/dovecot/imap/store-rejected-keyword-reverts",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_store_rejected_keyword_reverts, fixture_tear_down);
    g_test_add ("/dovecot/imap/store-dollar-keywords-persist",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_store_dollar_keywords_persist, fixture_tear_down);
    g_test_add ("/dovecot/imap/store-keyword-case-keeps-first-spelling",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_store_keyword_case_keeps_first_spelling, fixture_tear_down);
    g_test_add ("/dovecot/imap/fetch-body-marks-seen",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_fetch_body_marks_seen, fixture_tear_down);
    g_test_add ("/dovecot/imap/examine-is-read-only",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_examine_is_read_only, fixture_tear_down);
    g_test_add ("/dovecot/imap/expunge-hides-membership",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_expunge_hides_membership, fixture_tear_down);
    g_test_add ("/dovecot/imap/close-expunges-deleted",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_close_expunges_deleted, fixture_tear_down);
    g_test_add ("/dovecot/imap/append-assigns-next-uid",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_append_assigns_next_uid, fixture_tear_down);
    g_test_add ("/dovecot/imap/append-stores-flags",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_append_stores_flags, fixture_tear_down);
    g_test_add ("/dovecot/imap/multiappend-assigns-two-uids",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_multiappend_assigns_two_uids, fixture_tear_down);
    g_test_add ("/dovecot/imap/examine-append-is-refused",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_examine_append_is_refused, fixture_tear_down);
    g_test_add ("/dovecot/imap/oversize-append-is-limited",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_oversize_append_is_limited, fixture_tear_down);
    g_test_add ("/dovecot/imap/copy-assigns-next-uid",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_copy_assigns_next_uid, fixture_tear_down);
    g_test_add ("/dovecot/imap/copy-two-uids",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_copy_two_uids, fixture_tear_down);
    g_test_add ("/dovecot/imap/move-replaces-uid",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_move_replaces_uid, fixture_tear_down);
    g_test_add ("/dovecot/imap/failed-move-keeps-source",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_failed_move_keeps_source, fixture_tear_down);
    g_test_add ("/dovecot/imap/move-to-virtual-keeps-source",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_move_to_virtual_keeps_source, fixture_tear_down);
    g_test_add ("/dovecot/imap/copy-from-virtual-source",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_copy_from_virtual_source, fixture_tear_down);
    g_test_add ("/dovecot/imap/virtual-writes-are-refused",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_virtual_writes_are_refused, fixture_tear_down);
    g_test_add ("/dovecot/imap/status-matches-daemon-state",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_status_matches_daemon_state, fixture_tear_down);
    g_test_add ("/dovecot/imap/fetch-returns-original-bytes",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_fetch_returns_original_bytes, fixture_tear_down);
    g_test_add ("/dovecot/imap/select-missing-mailbox-is-nonexistent",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_select_missing_mailbox_is_nonexistent, fixture_tear_down);
    g_test_add ("/dovecot/imap/select-reports-unavailable-daemon",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_select_reports_unavailable_daemon, fixture_tear_down);
    g_test_add ("/dovecot/imap/status-x-guid-is-daemon-guid",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_status_x_guid_is_daemon_guid, fixture_tear_down);
    g_test_add ("/dovecot/imap/two-accounts-inbox-guids-differ",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_two_accounts_inbox_guids_differ, fixture_tear_down);
    g_test_add ("/dovecot/imap/guid-stable-across-sessions-restart-and-replay",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_guid_stable_across_sessions_restart_and_replay,
        fixture_tear_down);
    g_test_add ("/dovecot/imap/empty-daemon-guid-fails-only-guid-requests",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_empty_daemon_guid_fails_only_guid_requests, fixture_tear_down);
    g_test_add ("/dovecot/imap/empty-daemon-guid-logs-once",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_empty_daemon_guid_logs_once, fixture_tear_down);
    g_test_add ("/dovecot/imap/invalid-daemon-guid-is-server-error",
        ImapRealDaemonFixture, NULL, fixture_set_up,
        test_invalid_daemon_guid_is_server_error, fixture_tear_down);

    return g_test_run ();
}
