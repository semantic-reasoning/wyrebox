#include "wyrebox-build-config.h"
#include "wyrebox-daemon-config.h"
#if defined(WYREBOX_HAVE_CAPNP_SERIALIZATION) && \
    WYREBOX_HAVE_CAPNP_SERIALIZATION
#include "wyrebox-daemon-capnp-codec.h"
#endif
#include "wyrebox-daemon-connection-server.h"
#include "wyrebox-daemon-delivery-ingestion-service.h"
#include "wyrebox-daemon-delivery-materialization.h"
#include "wyrebox-daemon-duckdb-query-template-service.h"
#include "wyrebox-daemon-exit-code.h"
#include "wyrebox-daemon-fact-extraction.h"
#include "wyrebox-daemon-fact-mutation-service.h"
#include "wyrebox-daemon-flag-keyword-update-journal.h"
#include "wyrebox-daemon-memberships-copy-move-journal.h"
#include "wyrebox-daemon-message-append-journal.h"
#include "wyrebox-daemon-memberships-expunge-journal.h"
#include "wyrebox-daemon-mail-event-stream-service.h"
#include "wyrebox-daemon-mailbox-catalog-duckdb.h"
#include "wyrebox-daemon-mailbox-identity-adoption.h"
#include "wyrebox-daemon-message-fetch-service.h"
#include "wyrebox-daemon-message-search-duckdb.h"
#include "wyrebox-daemon-peer-account-authorizer.h"
#include "wyrebox-daemon-request-adapter.h"
#include "wyrebox-daemon-runtime.h"
#include "wyrebox-daemon-storage.h"
#include "wyrebox-daemon-wirelog-views.h"
#include "wyrebox-eml-ingestor.h"
#include "wyrebox-journal-writer.h"
#include "wyrebox-local-object-store.h"
#include "wyrebox-mailbox-identity-minter.h"

#include <chronoid/uuidv7.h>

#include <gio/gio.h>
#include <glib.h>
#include <glib-unix.h>
#include <sysexits.h>

typedef struct
{
    char *config_path;
    gboolean initialize_storage;
} WyreboxdOptions;

static void
wyreboxd_options_clear (WyreboxdOptions *options)
{
    if (options == NULL)
        return;

    g_clear_pointer (&options->config_path, g_free);
}

/* *INDENT-OFF* */
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (WyreboxdOptions, wyreboxd_options_clear)
/* *INDENT-ON* */

static gchar **
copy_argv (int argc, char **argv)
{
    gchar **copy = g_new0 (gchar *, argc + 1);

    for (int i = 0; i < argc; i++)
        copy[i] = g_strdup (argv[i]);

    return copy;
}

static gboolean
parse_options (int argc, char **argv, WyreboxdOptions *options, GError **error)
{
    g_auto (GStrv) mutable_argv = NULL;
    g_autoptr (GOptionContext) context = NULL;
    GOptionEntry entries[] = {
        {"config", 'c', 0, G_OPTION_ARG_STRING, &options->config_path,
         "WyreBox daemon config file", "PATH"},
        {"initialize-storage", 0, 0, G_OPTION_ARG_NONE,
         &options->initialize_storage,
         "Initialize or adopt the journal and object store, then exit", NULL},
        {NULL}
    };

    mutable_argv = copy_argv (argc, argv);
    context = g_option_context_new (NULL);
    g_option_context_set_help_enabled (context, FALSE);
    g_option_context_add_main_entries (context, entries, NULL);

    if (!g_option_context_parse_strv (context, &mutable_argv, error))
        return FALSE;

    if (mutable_argv[1] != NULL) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_ARGUMENT,
            "unexpected positional argument: %s", mutable_argv[1]);
        return FALSE;
    }

    if (options->config_path == NULL)
        options->config_path = g_strdup (WYREBOX_DAEMON_DEFAULT_CONFIG_PATH);

    return TRUE;
}

static gboolean
decode_request_frame (const WyreboxDaemonPeerCredentials *peer_credentials,
    GBytes *request, WyreboxDaemonDecodedRequestFrame *out_request_frame,
    gpointer *out_decoded_state, GDestroyNotify *out_decoded_state_clear,
    gpointer user_data, GError **error)
{
#if defined(WYREBOX_HAVE_CAPNP_SERIALIZATION) && \
    WYREBOX_HAVE_CAPNP_SERIALIZATION
    return wyrebox_daemon_capnp_codec_decode_request_frame (peer_credentials,
               request, out_request_frame, out_decoded_state,
               out_decoded_state_clear, user_data, error);
#else
    (void)peer_credentials;
    (void)request;
    (void)out_request_frame;
    (void)out_decoded_state;
    (void)out_decoded_state_clear;
    (void)user_data;

    g_set_error (error,
        G_IO_ERROR,
        G_IO_ERROR_NOT_SUPPORTED,
        "wyreboxd request framing is not available without Cap'n Proto");
    return FALSE;
#endif
}

static GBytes *
encode_response_frame (const WyreboxDaemonResponseFrame *response_frame,
    gpointer user_data, GError **error)
{
#if defined(WYREBOX_HAVE_CAPNP_SERIALIZATION) && \
    WYREBOX_HAVE_CAPNP_SERIALIZATION
    return wyrebox_daemon_capnp_codec_encode_response_frame (response_frame,
               user_data, error);
#else
    (void)response_frame;
    (void)user_data;

    g_set_error (error,
        G_IO_ERROR,
        G_IO_ERROR_NOT_SUPPORTED,
        "wyreboxd response framing is not available without Cap'n Proto");
    return NULL;
#endif
}

typedef struct
{
    GMainLoop *loop;
    GCancellable *drain_cancellable;
    gboolean stopping;
} WyreboxdShutdown;

static gboolean
quit_main_loop_on_signal (gpointer user_data)
{
    WyreboxdShutdown *shutdown = user_data;

    if (!shutdown->stopping) {
        shutdown->stopping = TRUE;
        g_main_loop_quit (shutdown->loop);
    } else if (shutdown->drain_cancellable != NULL) {
        g_cancellable_cancel (shutdown->drain_cancellable);
    }

    /* Keep GLib signal disposition so a second SIGTERM cuts the drain short. */
    return G_SOURCE_CONTINUE;
}

static void
apply_drain_timeout_override (WyreboxDaemonConnectionServer *server)
{
    const char *timeout_ms = g_getenv ("WYREBOXD_DRAIN_TIMEOUT_MS");
    guint64 parsed = 0;

    if (timeout_ms == NULL || timeout_ms[0] == '\0')
        return;
    if (!g_ascii_string_to_unsigned (timeout_ms, 10, 1, G_MAXUINT, &parsed,
        NULL))
        return;

    wyrebox_daemon_connection_server_set_drain_timeout (server,
        (guint)parsed);
}

static void
materialize_after_ingest (const WyreboxEmlIngestResult *result,
    gpointer user_data)
{
    (void)result;

    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry
        (user_data);
}

static void
materialize_after_fact_commit (const char *scope_id, gpointer user_data)
{
    (void)scope_id;

    wyrebox_daemon_delivery_materialization_catch_up_or_schedule_retry
        (user_data);
}

static gboolean
extract_account_facts (const char *account_id, guint *out_appended,
    gpointer user_data, GError **error)
{
    return wyrebox_daemon_fact_extraction_extract_account (user_data,
               account_id, out_appended, error);
}

static gboolean
refresh_wirelog_views (const char *account_id, gpointer user_data,
    GError **error)
{
    return wyrebox_daemon_wirelog_views_refresh_account (user_data,
               account_id, error);
}

/*
 * Loads the configured rules, views, and fact extraction rules, or leaves
 * @out_views and @out_extraction_rules NULL when the config has no [wirelog]
 * section. Without an extraction rules file only header facts are extracted.
 */
static gboolean
load_wirelog_views (WyreboxDaemonConfig *config,
    WyreboxDaemonWirelogViews **out_views,
    WyreboxFactExtractionRules **out_extraction_rules, GError **error)
{
    const char *rules_path = wyrebox_daemon_config_get_wirelog_rules_path
            (config);
    const char *extraction_rules_path =
        wyrebox_daemon_config_get_extraction_rules_path (config);
    g_autoptr (WyreboxDaemonWirelogViews) views = NULL;
    g_autoptr (WyreboxFactExtractionRules) extraction_rules = NULL;

    *out_views = NULL;
    *out_extraction_rules = NULL;
    if (rules_path == NULL)
        return TRUE;

    views = wyrebox_daemon_wirelog_views_new (rules_path, error);
    if (views == NULL)
        return FALSE;

    extraction_rules = extraction_rules_path != NULL ?
        wyrebox_fact_extraction_rules_new_from_file (extraction_rules_path,
            error) : wyrebox_fact_extraction_rules_new_empty ();
    if (extraction_rules == NULL)
        return FALSE;

    for (guint i = 0; i < wyrebox_daemon_config_get_n_views (config); i++) {
        if (!wyrebox_daemon_wirelog_views_add_view (views,
            wyrebox_daemon_config_get_view_id (config, i),
            wyrebox_daemon_config_get_view_imap_name (config, i),
            wyrebox_daemon_config_get_view_scope (config, i), error))
            return FALSE;
    }

    *out_views = g_steal_pointer (&views);
    *out_extraction_rules = g_steal_pointer (&extraction_rules);
    return TRUE;
}

/*
 * The mailbox GUID generator of the identity minter (ADR 0008). Only
 * wyreboxd wires libchronoid into the minter.
 */
static gchar *
generate_mailbox_guid (gpointer user_data, GError **error)
{
    chronoid_uuidv7_t id = { 0 };
    char text[CHRONOID_UUIDV7_STRING_LEN + 1] = { 0 };

    if (chronoid_uuidv7_new (&id) != CHRONOID_UUIDV7_OK) {
        g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
            "failed to generate mailbox GUID: no random source available");
        return NULL;
    }

    chronoid_uuidv7_format (&id, text);
    return g_strdup (text);
}

/*
 * Every account is extracted and refreshed by the first pass, which also
 * covers messages delivered before extraction was configured, rule changes,
 * and refreshes interrupted by a restart. Each refresh gives every view its
 * mailbox identity before the view's row is written (ADR 0008).
 */
static gboolean
attach_wirelog_views (WyreboxDaemonWirelogViews *views,
    WyreboxFactExtractionRules *extraction_rules,
    WyreboxDaemonDeliveryMaterialization *materialization,
    const char *catalog_path, WyreboxLocalObjectStore *object_store,
    WyreboxJournalWriter *journal_writer,
    WyreboxMailboxIdentityMinter *identity_minter, GError **error)
{
    g_auto (GStrv) accounts = NULL;
    g_autoptr (WyreboxDaemonFactExtraction) extraction = NULL;

    if (!wyrebox_daemon_wirelog_views_open_catalog (views, catalog_path,
        journal_writer, error))
        return FALSE;
    wyrebox_daemon_wirelog_views_set_identity_func (views,
        wyrebox_daemon_mailbox_identity_mint_derived_view,
        g_object_ref (identity_minter), g_object_unref);

    extraction = wyrebox_daemon_fact_extraction_new (catalog_path,
            extraction_rules, object_store, journal_writer, error);
    if (extraction == NULL)
        return FALSE;

    accounts = wyrebox_daemon_wirelog_views_list_accounts (views, error);
    if (accounts == NULL)
        return FALSE;

    wyrebox_daemon_delivery_materialization_set_extract_func (materialization,
        extract_account_facts, g_steal_pointer (&extraction), g_object_unref);
    wyrebox_daemon_delivery_materialization_set_refresh_func (materialization,
        refresh_wirelog_views, g_object_ref (views), g_object_unref);
    for (guint i = 0; accounts[i] != NULL; i++) {
        wyrebox_daemon_delivery_materialization_queue_refresh (materialization,
            accounts[i]);
    }

    return TRUE;
}

static int
initialize_storage (const char *journal_root_dir, const char *object_root_dir)
{
    g_autoptr (GError) error = NULL;
    g_autofree char *storage_id = NULL;
    gboolean already_initialized = FALSE;

    if (!wyrebox_daemon_storage_initialize (journal_root_dir, object_root_dir,
        &already_initialized, &storage_id, &error)) {
        g_printerr ("wyreboxd: %s\n", error->message);
        if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND) ||
            g_error_matches (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA) ||
            g_error_matches (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED))
            return wyrebox_daemon_exit_code_for_startup_error (error);
        return EX_OSERR;
    }

    if (already_initialized) {
        g_print ("wyreboxd: storage already initialized: storage ID %s\n",
            storage_id);
    } else {
        g_print ("wyreboxd: storage initialized: storage ID %s, journal %s, "
            "object store %s\n", storage_id, journal_root_dir,
            object_root_dir);
    }
    return EX_OK;
}

static int
run_daemon (int argc, char **argv)
{
    g_auto (WyreboxdOptions) options = { 0 };
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonConfig) config = NULL;
    g_autoptr (WyreboxDaemonMailboxCatalogDuckDB) mailbox_catalog = NULL;
    g_autoptr (WyreboxDaemonMailboxListService) mailbox_list_service = NULL;
    g_autoptr (WyreboxDaemonMailboxSelectService) mailbox_select_service = NULL;
    g_autoptr (WyreboxDeliveryFetcher) fetcher = NULL;
    g_autoptr (WyreboxDaemonMessageFetchService) message_fetch_service = NULL;
    g_autoptr (WyreboxDaemonMessageSearchService) message_search_service = NULL;
    g_autoptr (WyreboxLocalObjectStore) object_store = NULL;
    g_autoptr (WyreboxJournalWriter) journal_writer = NULL;
    g_autoptr (WyreboxDaemonDeliveryMaterialization) materialization = NULL;
    g_autoptr (WyreboxMailboxIdentityMinter) identity_minter = NULL;
    g_autoptr (WyreboxDaemonMailboxIdentityAdoptionScan) adoption_scan = NULL;
    guint adopted_identities = 0;
    g_autoptr (WyreboxEmlIngestor) ingestor = NULL;
    g_autoptr (WyreboxDaemonDeliveryIngestionService) delivery_service = NULL;
    g_autoptr (WyreboxDaemonDuckDBQueryTemplateService) query_template_service =
        NULL;
    g_autoptr (
        WyreboxDaemonFlagKeywordUpdateService) flag_keyword_update_service
        = NULL;
    g_autoptr (WyreboxDaemonMembershipsExpungeService)
    memberships_expunge_service = NULL;
    g_autoptr (WyreboxDaemonMembershipsCopyMoveService)
    memberships_copy_move_service = NULL;
    g_autoptr (WyreboxDaemonMessageAppendService) message_append_service =
        NULL;
    g_autoptr (WyreboxDaemonMailEventStreamService) mail_event_stream_service =
        NULL;
    g_autoptr (WyreboxDaemonWirelogViews) wirelog_views = NULL;
    g_autoptr (WyreboxFactExtractionRules) extraction_rules = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) fact_mutation_service = NULL;
    g_autoptr (WyreboxDaemonWirelogPredicateQueryService)
    wirelog_predicate_query_service = NULL;
    g_autoptr (WyreboxDaemonPeerAccountAuthorizer) peer_account_authorizer =
        NULL;
    g_autoptr (WyreboxDaemonRequestAdapter) request_adapter = NULL;
    g_autoptr (WyreboxDaemonConnectionServer) server = NULL;
    g_autoptr (GMainLoop) loop = NULL;
    g_autofree char *socket_path = NULL;
    g_autofree char *storage_id = NULL;
    WyreboxdShutdown shutdown_state = { 0 };
    WyreboxDaemonDeliveryStorageValidationReport storage_report = { 0 };
    const char *catalog_path = NULL;
    const char *journal_root_dir = NULL;
    const char *object_root_dir = NULL;
    guint abandoned = 0;

    if (!parse_options (argc, argv, &options, &error)) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_USAGE;
    }

    config = wyrebox_daemon_config_new_from_file (options.config_path, &error);
    if (config == NULL) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_CONFIG;
    }

    if (!wyrebox_daemon_config_validate_for_startup (config, &error)) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_CONFIG;
    }

    if (!load_wirelog_views (config, &wirelog_views, &extraction_rules,
        &error)) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_CONFIG;
    }

    socket_path = g_strdup (wyrebox_daemon_config_get_socket_path (config));
    catalog_path = wyrebox_daemon_config_get_catalog_path (config);
    journal_root_dir = wyrebox_daemon_config_get_journal_root_dir (config);
    object_root_dir = wyrebox_daemon_config_get_object_root_dir (config);

    if (options.initialize_storage)
        return initialize_storage (journal_root_dir, object_root_dir);

    if (!wyrebox_daemon_storage_check_initialized (journal_root_dir,
        object_root_dir, &storage_id, &error)) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return wyrebox_daemon_exit_code_for_startup_error (error);
    }
    g_message ("storage ID %s", storage_id);

    object_store = wyrebox_daemon_runtime_open_object_store (object_root_dir,
            &error);
    if (object_store == NULL) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return g_error_matches (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND) ?
               EX_TEMPFAIL : EX_OSERR;
    }

    if (!wyrebox_daemon_runtime_recover_and_validate_delivery_storage
            (journal_root_dir, object_root_dir, &storage_report, &error)) {
        g_printerr ("wyreboxd: delivery storage is invalid: %s\n",
            error->message);
        return wyrebox_daemon_exit_code_for_startup_error (error);
    }

    if (storage_report.object_failure_count > 0) {
        g_warning ("journaled deliveries with missing or corrupt raw "
            "objects: %" G_GUINT64_FORMAT ", first at journal sequence %"
            G_GUINT64_FORMAT "; delivery catch-up holds the affected accounts",
            storage_report.object_failure_count,
            storage_report.first_object_failure_sequence);
    }

    journal_writer = wyrebox_journal_writer_new (journal_root_dir, &error);
    if (journal_writer == NULL) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_OSERR;
    }

    if (!wyrebox_daemon_runtime_prepare_catalog (journal_root_dir,
        catalog_path, FALSE, &error)) {
        g_printerr ("wyreboxd: catalog preparation failed: %s\n",
            error->message);
        return wyrebox_daemon_exit_code_for_startup_error (error);
    }

    mailbox_catalog = wyrebox_daemon_mailbox_catalog_duckdb_new (catalog_path,
            &error);
    if (mailbox_catalog == NULL) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_OSERR;
    }

    mailbox_list_service =
        wyrebox_daemon_mailbox_catalog_duckdb_new_list_service (catalog_path,
            &error);
    if (mailbox_list_service == NULL) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_OSERR;
    }

    mailbox_select_service =
        wyrebox_daemon_mailbox_catalog_duckdb_new_select_service (catalog_path,
            &error);
    if (mailbox_select_service == NULL) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_OSERR;
    }

    fetcher = wyrebox_delivery_fetcher_new_duckdb (catalog_path, object_store,
            &error);
    if (fetcher == NULL) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_OSERR;
    }
    message_fetch_service =
        wyrebox_daemon_message_fetch_service_new_for_fetcher (fetcher);

    message_search_service =
        wyrebox_daemon_message_search_service_new_duckdb (catalog_path,
            &error);
    if (message_search_service == NULL) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_OSERR;
    }

    materialization = wyrebox_daemon_delivery_materialization_new
            (catalog_path, journal_root_dir, journal_writer, object_store,
            &error);
    if (materialization == NULL) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_OSERR;
    }

    /*
     * Rebuilt from the journal before anything can append, so it sees every
     * durable identity (ADR 0008). The same read collects the keys startup
     * adoption needs, so adoption reads only what was appended after it.
     */
    adoption_scan = wyrebox_daemon_mailbox_identity_adoption_scan_new ();
    identity_minter = wyrebox_mailbox_identity_minter_new_with_observer (
        journal_root_dir, journal_writer, generate_mailbox_guid, NULL, NULL,
        wyrebox_daemon_mailbox_identity_adoption_scan_observe, adoption_scan,
        &error);
    if (identity_minter == NULL) {
        g_printerr ("wyreboxd: mailbox identity registry: %s\n",
            error->message);
        return wyrebox_daemon_exit_code_for_startup_error (error);
    }

    if (wirelog_views != NULL && !attach_wirelog_views (wirelog_views,
        extraction_rules, materialization, catalog_path, object_store,
        journal_writer, identity_minter, &error)) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_OSERR;
    }

    if (!wyrebox_daemon_delivery_materialization_catch_up (materialization,
        &error)) {
        g_printerr ("wyreboxd: delivery materialization failed: %s\n",
            error->message);
        return wyrebox_daemon_exit_code_for_startup_error (error);
    }

    /*
     * Mailboxes created before identities existed get one, and the second
     * pass materializes it before any client can see the mailbox (ADR 0008).
     */
    if (!wyrebox_daemon_mailbox_identity_adopt_scanned (identity_minter,
        materialization, journal_writer, journal_root_dir, adoption_scan,
        &adopted_identities, &error)) {
        g_printerr ("wyreboxd: mailbox identity adoption: %s\n",
            error->message);
        return wyrebox_daemon_exit_code_for_startup_error (error);
    }
    g_clear_pointer (&adoption_scan,
        wyrebox_daemon_mailbox_identity_adoption_scan_free);
    if (adopted_identities > 0)
        g_message ("adopted %u mailbox identities", adopted_identities);
    if (!wyrebox_daemon_delivery_materialization_catch_up (materialization,
        &error)) {
        g_printerr ("wyreboxd: delivery materialization failed: %s\n",
            error->message);
        return wyrebox_daemon_exit_code_for_startup_error (error);
    }

    query_template_service =
        wyrebox_daemon_duckdb_query_template_service_new_duckdb (catalog_path,
            &error);
    if (query_template_service == NULL) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_OSERR;
    }
    wyrebox_daemon_duckdb_query_template_service_set_audit_writer
        (query_template_service, journal_writer);

    mail_event_stream_service =
        wyrebox_daemon_mail_event_stream_service_new_from_journal_writer
            (journal_root_dir, journal_writer, &error);
    if (mail_event_stream_service == NULL) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_OSERR;
    }

    flag_keyword_update_service =
        wyrebox_daemon_flag_keyword_update_service_new_journaled (catalog_path,
            journal_writer, materialization, &error);
    if (flag_keyword_update_service == NULL) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_OSERR;
    }

    memberships_expunge_service =
        wyrebox_daemon_memberships_expunge_service_new_journaled (catalog_path,
            journal_writer, materialization, &error);
    if (memberships_expunge_service == NULL) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_OSERR;
    }

    memberships_copy_move_service =
        wyrebox_daemon_memberships_copy_move_service_new_journaled (
        catalog_path,
        journal_writer, materialization, &error);
    if (memberships_copy_move_service == NULL) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_OSERR;
    }

    message_append_service =
        wyrebox_daemon_message_append_service_new_journaled (catalog_path,
            journal_writer, object_store, materialization, identity_minter,
            &error);
    if (message_append_service == NULL) {
        g_printerr ("wyreboxd: %s\n", error->message);
        return EX_OSERR;
    }

    ingestor = wyrebox_eml_ingestor_new_with_journal (object_store,
            journal_writer);
    wyrebox_daemon_mailbox_identity_install_delivery_minting (ingestor,
        identity_minter, materialization);
    delivery_service =
        wyrebox_daemon_delivery_ingestion_service_new_with_ingestor (ingestor);
    wyrebox_daemon_delivery_ingestion_service_set_post_ingest_hook
        (delivery_service, materialize_after_ingest,
        g_object_ref (materialization), g_object_unref);
    fact_mutation_service =
        wyrebox_daemon_fact_mutation_service_new (journal_writer);
    wyrebox_daemon_fact_mutation_service_set_commit_hook
        (fact_mutation_service, materialize_after_fact_commit,
        g_object_ref (materialization), g_object_unref);
    if (wirelog_views != NULL) {
        wirelog_predicate_query_service =
            wyrebox_daemon_wirelog_views_new_predicate_query_service
                (wirelog_views);
        wyrebox_daemon_wirelog_predicate_query_service_set_audit_writer
            (wirelog_predicate_query_service, journal_writer);
    }
    request_adapter = wyrebox_daemon_request_adapter_new (delivery_service,
            fact_mutation_service,
            mailbox_list_service, mailbox_select_service,
            message_fetch_service, message_search_service,
            wirelog_predicate_query_service,
            flag_keyword_update_service, decode_request_frame, NULL, NULL,
            encode_response_frame, NULL, NULL);
    wyrebox_daemon_request_adapter_set_duckdb_query_template_service
        (request_adapter, query_template_service);
    wyrebox_daemon_request_adapter_set_mail_event_stream_service
        (request_adapter, mail_event_stream_service);
    wyrebox_daemon_request_adapter_set_memberships_expunge_service
        (request_adapter, memberships_expunge_service);
    wyrebox_daemon_request_adapter_set_memberships_copy_move_service
        (request_adapter, memberships_copy_move_service);
    wyrebox_daemon_request_adapter_set_message_append_service
        (request_adapter, message_append_service);
    peer_account_authorizer =
        wyrebox_daemon_peer_account_authorizer_new (config);
    wyrebox_daemon_request_adapter_set_peer_account_authorizer
        (request_adapter, peer_account_authorizer);
    server = wyrebox_daemon_connection_server_new (socket_path,
            request_adapter);

    /*
     * Clients treat the socket as readiness, so the handlers must be in place
     * before it appears; a signal caught before g_main_loop_run() stays pending
     * and quits the loop on its first iteration.
     */
    loop = g_main_loop_new (NULL, FALSE);
    shutdown_state.loop = loop;
    shutdown_state.drain_cancellable = g_cancellable_new ();
    shutdown_state.stopping = FALSE;
    apply_drain_timeout_override (server);
    (void)g_unix_signal_add (SIGTERM, quit_main_loop_on_signal,
        &shutdown_state);
    (void)g_unix_signal_add (SIGINT, quit_main_loop_on_signal, &shutdown_state);

    if (!wyrebox_daemon_connection_server_start (server, &error)) {
        g_printerr ("wyreboxd: %s\n", error->message);
        wyrebox_daemon_delivery_materialization_stop (materialization);
        g_clear_object (&shutdown_state.drain_cancellable);
        return EX_OSERR;
    }

    g_main_loop_run (loop);
    wyrebox_daemon_delivery_materialization_stop (materialization);

    if (!wyrebox_daemon_connection_server_stop (server,
        shutdown_state.drain_cancellable, &abandoned, &error)) {
        g_printerr ("wyreboxd: %s\n", error->message);
        g_clear_object (&shutdown_state.drain_cancellable);
        return EX_OSERR;
    }

    g_clear_object (&shutdown_state.drain_cancellable);
    if (abandoned > 0)
        return EX_TEMPFAIL;

    return EX_OK;
}

int
main (int argc, char **argv)
{
    return run_daemon (argc, argv);
}
