#include "wyrebox-daemon-request-router.h"
#include "wyrebox-daemon-flag-keyword-update-request.h"
#include "wyrebox-daemon-memberships-copy-move-request.h"
#include "wyrebox-daemon-memberships-copy-move-service.h"
#include "wyrebox-daemon-memberships-expunge-request.h"
#include "wyrebox-daemon-message-append-request.h"
#include "wyrebox-daemon-message-append-service.h"
#include "wyrebox-daemon-delivery-ingestion-request.h"
#include "wyrebox-daemon-mailbox-status-request.h"
#include "wyrebox-journal-reader.h"

#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>

static gboolean
route_without_wirelog (WyreboxDaemonDeliveryIngestionService *delivery,
    WyreboxDaemonFactMutationService *fact,
    WyreboxDaemonMailboxListService *list,
    WyreboxDaemonMailboxSelectService *select,
    WyreboxDaemonMessageFetchService *fetch,
    WyreboxDaemonMessageSearchService *search,
    WyreboxDaemonFlagKeywordUpdateService *flag,
    const WyreboxDaemonDecodedRequestFrame *frame,
    WyreboxDaemonResponseFrame *out, GError **error)
{
    return wyrebox_daemon_request_router_route (delivery, fact, list, select,
               fetch, search, NULL, NULL, NULL, flag, NULL, NULL, NULL, frame,
               out, error);
}

static gboolean
route_with_wirelog (WyreboxDaemonWirelogPredicateQueryService *wirelog,
    const WyreboxDaemonDecodedRequestFrame *frame,
    WyreboxDaemonResponseFrame *out, GError **error)
{
    return wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL, NULL,
               NULL, NULL, wirelog, NULL, NULL, NULL, NULL, NULL, frame, out,
               error);
}

static gboolean
route_with_duckdb_query_template (WyreboxDaemonDuckDBQueryTemplateService
    *duckdb, const WyreboxDaemonDecodedRequestFrame *frame,
    WyreboxDaemonResponseFrame *out, GError **error)
{
    return wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL, NULL,
               NULL, NULL, NULL, duckdb, NULL, NULL, NULL, NULL, frame, out,
               error);
}

static gboolean
route_with_mail_event_stream (WyreboxDaemonMailEventStreamService
    *mail_event_stream, const WyreboxDaemonDecodedRequestFrame *frame,
    WyreboxDaemonResponseFrame *out, GError **error)
{
    return wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL, NULL,
               NULL, mail_event_stream, NULL, NULL, NULL, NULL, NULL, NULL,
               frame, out, error);
}

static gboolean
route_with_memberships_expunge (WyreboxDaemonMembershipsExpungeService *service,
    const WyreboxDaemonDecodedRequestFrame *frame,
    WyreboxDaemonResponseFrame *out, GError **error)
{
    return wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL, NULL,
               NULL, NULL, NULL, NULL, NULL, service, NULL, NULL, frame, out,
               error);
}

static gboolean
route_with_memberships_copy (WyreboxDaemonMembershipsCopyMoveService *service,
    const WyreboxDaemonDecodedRequestFrame *frame,
    WyreboxDaemonResponseFrame *out, GError **error)
{
    return wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL, NULL,
               NULL, NULL, NULL, NULL, NULL, NULL, service, NULL, frame, out,
               error);
}

static gboolean
route_with_message_append (WyreboxDaemonMessageAppendService *service,
    const WyreboxDaemonDecodedRequestFrame *frame,
    WyreboxDaemonResponseFrame *out, GError **error)
{
    return wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL, NULL,
               NULL, NULL, NULL, NULL, NULL, NULL, NULL, service, frame, out,
               error);
}

#define wyrebox_daemon_request_router_route route_without_wirelog

static void
remove_tree (const char *path)
{
    g_autoptr (GDir) dir = NULL;
    const char *entry = NULL;

    dir = g_dir_open (path, 0, NULL);
    if (dir == NULL) {
        (void)g_remove (path);
        return;
    }

    while ((entry = g_dir_read_name (dir)) != NULL) {
        g_autofree char *child = g_build_filename (path, entry, NULL);

        remove_tree (child);
    }

    (void)g_rmdir (path);
}

static void
assert_journal_is_empty (const char *root)
{
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalReader) reader = NULL;
    g_auto (WyreboxJournalRecord) record = { 0 };
    gboolean eof = FALSE;

    reader = wyrebox_journal_reader_new (root, &error);
    g_assert_no_error (error);
    g_assert_false (wyrebox_journal_reader_read_next (reader,
        &record, &eof, &error));
    g_assert_no_error (error);
    g_assert_true (eof);
}

static gboolean
append_fixture_mailboxes (const WyreboxDaemonRequestIdentity *identity,
    const WyreboxDaemonMailboxListRequest *request,
    WyreboxDaemonMailboxListResult *out_result,
    gpointer user_data, GError **error)
{
    gboolean *was_called = user_data;

    g_assert_cmpstr (identity->request_id, ==, "request-list");
    g_assert_cmpstr (identity->account_identity, ==, "account-1");
    g_assert_cmpstr (request->account_identity, ==, "account-1");
    g_assert_cmpstr (request->namespace_prefix, ==, "");
    *was_called = TRUE;

    wyrebox_daemon_mailbox_list_result_init_empty (out_result);
    g_assert_true (wyrebox_daemon_mailbox_list_result_append_entry (out_result,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
        "mailbox-inbox", "INBOX", NULL, "/", "\\Inbox", TRUE,
        WYREBOX_DAEMON_MAILBOX_LIST_CHILD_STATE_HAS_NO_CHILDREN, error));
    g_assert_true (wyrebox_daemon_mailbox_list_result_append_entry (out_result,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL,
        "view-project-a", "Projects/Project A", NULL, "/", NULL, TRUE,
        WYREBOX_DAEMON_MAILBOX_LIST_CHILD_STATE_UNKNOWN, error));

    return TRUE;
}

static gboolean
fail_mailbox_list_without_error (const WyreboxDaemonRequestIdentity *identity,
    const WyreboxDaemonMailboxListRequest *request,
    WyreboxDaemonMailboxListResult *out_result,
    gpointer user_data, GError **error)
{
    gboolean *was_called = user_data;

    *was_called = TRUE;
    return FALSE;
}

static gboolean
update_flag_keyword_fixture (const WyreboxDaemonRequestIdentity *identity,
    const WyreboxDaemonFlagKeywordUpdateRequest *request,
    WyreboxDaemonSuccessReceipt *out_receipt, gpointer user_data,
    GError **error)
{
    gboolean *was_called = user_data;

    g_assert_cmpstr (identity->request_id, ==, "request-flag-keyword");
    g_assert_cmpstr (identity->caller_identity, ==, "dovecot");
    g_assert_cmpstr (identity->account_identity, ==, "account-1");
    g_assert_cmpstr (identity->tool_identity, ==, "dovecot-storage");
    g_assert_cmpstr (request->account_identity, ==, "account-1");
    g_assert_cmpstr (request->mailbox_id, ==, "mailbox-inbox");
    g_assert_cmpuint (request->uid_validity, ==, 77);
    g_assert_cmpuint (request->mailbox_uid, ==, 42);
    g_assert_cmpint (request->mode, ==,
        WYREBOX_DAEMON_FLAG_KEYWORD_UPDATE_MODE_SET);

    if (was_called != NULL)
        *was_called = TRUE;

    out_receipt->request_id = g_strdup (identity->request_id);
    out_receipt->durable_marker = g_strdup ("journal:10:20");
    out_receipt->journal_offset = 10;
    out_receipt->journal_sequence = 20;
    out_receipt->summary = g_strdup ("flag_keyword_update mode=set");
    return TRUE;
}

static gboolean
copy_move_memberships_fixture (const WyreboxDaemonRequestIdentity *identity,
    gboolean is_move, const WyreboxDaemonMembershipsCopyMoveRequest *request,
    WyreboxDaemonSuccessReceipt *out_receipt, gpointer user_data,
    GError **error)
{
    gboolean *was_called = user_data;

    (void)is_move;
    (void)request;
    (void)error;

    g_assert_cmpstr (identity->request_id, ==, "request-copy");

    if (was_called != NULL)
        *was_called = TRUE;

    wyrebox_daemon_success_receipt_clear (out_receipt);
    out_receipt->request_id = g_strdup ("request-copy");
    out_receipt->durable_marker = g_strdup ("journal:10:20");
    out_receipt->journal_offset = 10;
    out_receipt->journal_sequence = 20;
    out_receipt->summary = g_strdup ("memberships_copied pairs=1:3");
    return TRUE;
}

static gboolean
expunge_memberships_fixture (const WyreboxDaemonRequestIdentity *identity,
    const WyreboxDaemonMembershipsExpungeRequest *request,
    WyreboxDaemonSuccessReceipt *out_receipt, gpointer user_data,
    GError **error)
{
    gboolean *was_called = user_data;

    (void)error;

    g_assert_cmpstr (identity->request_id, ==, "request-expunge");
    g_assert_cmpuint (request->n_uids, ==, 2);
    g_assert_cmpuint (request->uids[0], ==, 1);

    if (was_called != NULL)
        *was_called = TRUE;

    out_receipt->request_id = g_strdup (identity->request_id);
    out_receipt->durable_marker = g_strdup ("journal:10:20");
    out_receipt->journal_offset = 10;
    out_receipt->journal_sequence = 20;
    out_receipt->summary = g_strdup ("memberships_expunge mailbox_id=mbox");
    return TRUE;
}

static gboolean
append_message_fixture (const WyreboxDaemonRequestIdentity *identity,
    const WyreboxDaemonMessageAppendRequest *request,
    WyreboxDaemonSuccessReceipt *out_receipt, gpointer user_data,
    GError **error)
{
    gboolean *was_called = user_data;

    (void)request;
    (void)error;

    if (was_called != NULL)
        *was_called = TRUE;

    out_receipt->request_id = g_strdup (identity->request_id);
    out_receipt->durable_marker = g_strdup ("journal:10:20");
    out_receipt->journal_offset = 10;
    out_receipt->journal_sequence = 20;
    out_receipt->summary = g_strdup ("message_appended pairs=1:3");
    return TRUE;
}

static gboolean
query_wirelog_predicate_fixture (const WyreboxDaemonRequestIdentity *identity,
    const WyreboxDaemonWirelogPredicateQueryRequest *request,
    WyreboxDaemonStreamChunkFrame *out_chunk, gpointer user_data,
    GError **error)
{
    gboolean *was_called = user_data;
    g_autoptr (GBytes) bytes = g_bytes_new_static ("rows", strlen ("rows"));

    g_assert_cmpstr (identity->request_id, ==, "request-wirelog-query");
    g_assert_cmpstr (identity->caller_identity, ==, "trusted-tool");
    g_assert_cmpstr (identity->account_identity, ==, "account-1");
    g_assert_cmpstr (request->query_id, ==, "query-1");
    g_assert_cmpstr (request->predicate_id, ==, "show_in_virtual_folder.v1");
    g_assert_cmpstr (request->scope_id, ==, "account-1");
    g_assert_null (request->bindings[0]);

    *was_called = TRUE;
    return wyrebox_daemon_stream_chunk_frame_init (out_chunk,
               identity->request_id,
               NULL, request->query_id, identity->correlation_id, 0, bytes,
               TRUE, error);
}

static gboolean
query_duckdb_template_fixture (const WyreboxDaemonRequestIdentity *identity,
    const WyreboxDaemonDuckDBQueryTemplateRequest *request,
    WyreboxDaemonStreamChunkFrame *out_chunk, gpointer user_data,
    GError **error)
{
    gboolean *was_called = user_data;
    g_autoptr (GBytes) bytes =
        g_bytes_new_static ("duckdb-rows", strlen ("duckdb-rows"));

    g_assert_cmpstr (identity->request_id, ==, "request-duckdb-query");
    g_assert_cmpstr (identity->caller_identity, ==, "admin-cli");
    g_assert_cmpstr (identity->account_identity, ==, "account-1");
    g_assert_cmpstr (request->query_id, ==, "query-1");
    g_assert_cmpstr (request->template_id, ==, "mailbox.uid_map.v1");
    g_assert_cmpstr (request->scope_id, ==, "account-1");
    g_assert_cmpstr (request->parameters[0], ==, "mailbox-inbox");
    g_assert_null (request->parameters[1]);

    *was_called = TRUE;
    return wyrebox_daemon_stream_chunk_frame_init (out_chunk,
               identity->request_id,
               NULL, request->query_id, identity->correlation_id, 0, bytes,
               TRUE, error);
}

typedef struct
{
    gboolean *was_called;
} MailEventStreamFixture;

static gboolean
stream_mail_events_fixture (const WyreboxDaemonRequestIdentity *identity,
    const WyreboxDaemonMailEventStreamRequest *request,
    WyreboxDaemonStreamChunkFrame *out_chunk, gpointer user_data,
    GError **error)
{
    MailEventStreamFixture *fixture = user_data;
    g_autoptr (GBytes) bytes =
        g_bytes_new_static ("mail-event-rows", strlen ("mail-event-rows"));

    g_assert_cmpstr (identity->request_id, ==, "request-mail-event");
    g_assert_cmpstr (identity->caller_identity, ==, "dovecot");
    g_assert_cmpstr (identity->account_identity, ==, "account-1");
    g_assert_cmpstr (request->account_identity, ==, "account-1");
    g_assert_cmpstr (request->mailbox_identity, ==, "mailbox-inbox");
    g_assert_cmpstr (request->event_type, ==, "MessageDelivered");
    g_assert_cmpuint (request->after_journal_offset, ==, 41);
    g_assert_cmpuint (request->after_journal_sequence, ==, 6);

    if (fixture != NULL && fixture->was_called != NULL)
        *fixture->was_called = TRUE;

    return wyrebox_daemon_stream_chunk_frame_init (out_chunk,
               identity->request_id,
               NULL, "mail-event-stream", identity->correlation_id, 0, bytes,
               TRUE,
               error);
}

static gboolean
select_fixture_mailbox (const WyreboxDaemonRequestIdentity *identity,
    const WyreboxDaemonMailboxSelectRequest *request,
    WyreboxDaemonMailboxSelectResult *out_result,
    gpointer user_data, GError **error)
{
    gboolean *was_called = user_data;

    g_assert_cmpstr (identity->request_id, ==, "request-select");
    g_assert_cmpstr (identity->account_identity, ==, "account-1");
    g_assert_cmpstr (request->account_identity, ==, "account-1");
    g_assert_cmpstr (request->mailbox_id, ==, "mailbox-inbox");
    g_assert_null (request->mailbox_name);
    *was_called = TRUE;

    return wyrebox_daemon_mailbox_select_result_init (out_result,
               WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
               "mailbox-inbox", "INBOX", NULL, 77, 42, 123, error);
}

static gboolean
status_fixture_mailbox (const WyreboxDaemonRequestIdentity *identity,
    const WyreboxDaemonMailboxSelectRequest *request,
    WyreboxDaemonMailboxSelectResult *out_result,
    gpointer user_data, GError **error)
{
    gboolean *was_called = user_data;

    g_assert_cmpstr (identity->request_id, ==, "request-status");
    g_assert_cmpstr (identity->caller_identity, ==, "dovecot");
    g_assert_cmpstr (identity->account_identity, ==, "account-1");
    g_assert_cmpstr (request->account_identity, ==, "account-1");
    g_assert_cmpstr (request->mailbox_id, ==, "mailbox-inbox");
    g_assert_null (request->mailbox_name);

    *was_called = TRUE;
    return wyrebox_daemon_mailbox_select_result_init (out_result,
               WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
               "mailbox-inbox", "INBOX", NULL, 77, 42, 123, error);
}

static void
test_request_router_routes_mail_event_stream (void)
{
    gboolean was_called = FALSE;
    MailEventStreamFixture fixture = { &was_called };
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMailEventStreamService) service = NULL;
    g_auto (WyreboxDaemonMailEventStreamRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_mail_event_stream_request_init (&request,
        "account-1", "mailbox-inbox", NULL, "MessageDelivered", 41, 6,
        1000, 2000, &error));
    g_assert_no_error (error);

    service = wyrebox_daemon_mail_event_stream_service_new
            (stream_mail_events_fixture, &fixture, NULL);
    g_assert_nonnull (service);

    request_frame.request_id = "request-mail-event";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "corr-mail-event";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MAIL_EVENT_STREAM;
    request_frame.mail_event_stream = &request;

    g_assert_true (route_with_mail_event_stream (service, &request_frame,
        &frame, &error));
    g_assert_no_error (error);
    g_assert_true (was_called);
    g_assert_cmpint (frame.kind, ==,
        WYREBOX_DAEMON_RESPONSE_FRAME_STREAM_CHUNK);
    g_assert_cmpstr (frame.request_id, ==, "request-mail-event");
    g_assert_cmpstr (frame.correlation_id, ==, "corr-mail-event");
    g_assert_cmpstr (frame.stream_chunk.query_id, ==, "mail-event-stream");
}

static void
test_request_router_maps_mail_event_stream_denial_to_error_frame (void)
{
    gboolean was_called = FALSE;
    MailEventStreamFixture fixture = { &was_called };
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMailEventStreamService) service = NULL;
    g_auto (WyreboxDaemonMailEventStreamRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_mail_event_stream_request_init (&request,
        "account-1", NULL, NULL, NULL, 0, 0, 0, 0, &error));
    g_assert_no_error (error);

    service = wyrebox_daemon_mail_event_stream_service_new
            (stream_mail_events_fixture, &fixture, NULL);

    request_frame.request_id = "request-mail-event";
    request_frame.caller_identity = "postfix-helper";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "postfix-pipe";
    request_frame.correlation_id = "corr-mail-event";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MAIL_EVENT_STREAM;
    request_frame.mail_event_stream = &request;

    g_assert_true (route_with_mail_event_stream (service, &request_frame,
        &frame, &error));
    g_assert_no_error (error);
    g_assert_false (was_called);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-mail-event");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMISSION_DENIED);
}

static void
test_request_router_rejects_missing_mail_event_stream_payload (void)
{
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMailEventStreamService) service = NULL;
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };
    gboolean was_called = FALSE;
    MailEventStreamFixture fixture = { &was_called };

    request_frame.request_id = "request-mail-event";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "corr-mail-event";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MAIL_EVENT_STREAM;
    request_frame.mail_event_stream = NULL;

    service = wyrebox_daemon_mail_event_stream_service_new
            (stream_mail_events_fixture, &fixture, NULL);
    g_assert_nonnull (service);

    g_assert_true (route_with_mail_event_stream (service, &request_frame,
        &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_rejects_missing_mail_event_stream_service (void)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMailEventStreamRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_mail_event_stream_request_init (&request,
        "account-1", "mailbox-inbox", NULL, "MessageDelivered", 41, 6,
        1000, 2000, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-mail-event";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "corr-mail-event";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MAIL_EVENT_STREAM;
    request_frame.mail_event_stream = &request;

    g_assert_true (route_with_mail_event_stream (NULL, &request_frame, &frame,
        &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static gboolean
fetch_message_fixture (const WyreboxDaemonRequestIdentity *identity,
    const WyreboxDaemonMessageFetchRequest *request,
    WyreboxDaemonStreamChunkFrame *out_chunk,
    gpointer user_data, GError **error)
{
    const char *payload = "message-bytes";
    g_autoptr (GBytes) bytes = NULL;
    gboolean *was_called = user_data;

    g_assert_nonnull (was_called);
    *was_called = TRUE;

    g_assert_cmpstr (identity->request_id, ==, "request-fetch");
    g_assert_cmpstr (identity->caller_identity, ==, "dovecot");
    g_assert_cmpstr (identity->account_identity, ==, "account-1");
    g_assert_cmpstr (request->account_identity, ==, "account-1");
    g_assert_cmpstr (request->mailbox_id, ==, "mailbox-inbox");
    g_assert_cmpuint (request->uid_validity, ==, 77);
    g_assert_cmpuint (request->mailbox_uid, ==, 42);

    bytes = g_bytes_new_static (payload, strlen (payload));

    return wyrebox_daemon_stream_chunk_frame_init (out_chunk,
               identity->request_id,
               "message-1", NULL, identity->correlation_id, 0, bytes, TRUE,
               error);
}

static gboolean
search_messages_fixture (const WyreboxDaemonRequestIdentity *identity,
    const WyreboxDaemonMessageSearchRequest *request,
    WyreboxDaemonStreamChunkFrame *out_chunk,
    gpointer user_data, GError **error)
{
    const char *payload = "message-uids";
    g_autoptr (GBytes) bytes = NULL;
    gboolean *was_called = user_data;

    g_assert_nonnull (was_called);
    *was_called = TRUE;

    g_assert_cmpstr (identity->request_id, ==, "request-search");
    g_assert_cmpstr (identity->caller_identity, ==, "dovecot");
    g_assert_cmpstr (identity->account_identity, ==, "account-1");
    g_assert_cmpstr (request->account_identity, ==, "account-1");
    g_assert_cmpstr (request->mailbox_id, ==, "mailbox-inbox");
    g_assert_cmpuint (request->uid_validity, ==, 77);
    g_assert_cmpuint (request->n_criteria, ==, 0);

    bytes = g_bytes_new_static (payload, strlen (payload));

    return wyrebox_daemon_stream_chunk_frame_init (out_chunk,
               identity->request_id,
               NULL, "query-1", identity->correlation_id, 0, bytes, TRUE,
               error);
}

static gboolean
ingest_delivery_fixture (const WyreboxDaemonRequestIdentity *identity,
    const WyreboxDaemonDeliveryIngestionRequest *request,
    WyreboxEmlIngestResult *out_result, gpointer user_data, GError **error)
{
    gboolean *was_called = user_data;

    g_assert_cmpstr (identity->request_id, ==, "request-delivery");
    g_assert_cmpstr (identity->caller_identity, ==, "postfix");
    g_assert_cmpstr (identity->account_identity, ==, "account-1");
    g_assert_cmpstr (identity->tool_identity, ==, "postfix");
    g_assert_cmpstr (request->delivery_id, ==, "delivery-123");
    g_assert_cmpstr (request->queue_id, ==, "queue-1");
    g_assert_cmpstr (request->recipients[0], ==, "alice@example.com");
    g_assert_cmpuint (g_bytes_get_size (request->message_bytes), ==, 12);

    if (was_called != NULL)
        *was_called = TRUE;

    out_result->object_key = g_strdup ("sha256:"
            "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
    out_result->size_bytes = 12;
    out_result->journal_offset = 8192;
    out_result->journal_sequence = 9;
    return TRUE;
}

static void
test_request_router_routes_fact_mutation (void)
{
    const char *args[] = { "mail-1", NULL };
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-request-router-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_auto (WyreboxDaemonFactMutationRequest) mutation = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_nonnull (root);
    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&mutation,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "project_mention", "account-1", args, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-1";
    request_frame.caller_identity = "trusted-tool";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "fact-importer";
    request_frame.correlation_id = "correlation-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_FACT_MUTATION;
    request_frame.fact_mutation = &mutation;

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, service, NULL,
        NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_SUCCESS);
    g_assert_cmpstr (frame.request_id, ==, "request-1");
    g_assert_cmpstr (frame.correlation_id, ==, "correlation-1");
    g_assert_cmpstr (frame.success.durable_marker, ==, "journal:0:1");

    remove_tree (root);
}

static void
test_request_router_rejects_unauthorized_fact_mutation_with_error_frame (void)
{
    const char *args[] = { "mail-1", NULL };
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-request-router-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_auto (WyreboxDaemonFactMutationRequest) mutation = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_nonnull (root);
    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&mutation,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "project_mention", "account-1", args, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-1";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "fact-importer";
    request_frame.correlation_id = "correlation-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_FACT_MUTATION;
    request_frame.fact_mutation = &mutation;

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, service, NULL,
        NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-1");
    g_assert_cmpstr (frame.correlation_id, ==, "correlation-1");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMISSION_DENIED);

    assert_journal_is_empty (root);
    remove_tree (root);
}

static void
test_request_router_rejects_missing_fact_mutation_payload (void)
{
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-request-router-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_nonnull (root);

    request_frame.request_id = "request-1";
    request_frame.caller_identity = "trusted-tool";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "fact-importer";
    request_frame.correlation_id = "correlation-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_FACT_MUTATION;
    request_frame.fact_mutation = NULL;

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, service, NULL,
        NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-1");
    g_assert_cmpstr (frame.correlation_id, ==, "correlation-1");
    g_assert_cmpstr (frame.error.request_id, ==, "request-1");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);

    assert_journal_is_empty (root);
    remove_tree (root);
}

static void
init_fact_batch_router_mutation (WyreboxDaemonFactMutationRequest *request,
    WyreboxDaemonFactMutationKind kind)
{
    const char *args[] = { "mail-1", NULL };
    g_autoptr (GError) error = NULL;

    g_assert_true (wyrebox_daemon_fact_mutation_request_init (request,
        kind, "project_mention", "account-1", args, &error));
    g_assert_no_error (error);
}

static void
test_request_router_routes_fact_batch_import (void)
{
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-request-router-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_auto (WyreboxDaemonFactMutationRequest) insert = { 0 };
    g_auto (WyreboxDaemonFactMutationRequest) retract = { 0 };
    g_auto (WyreboxDaemonFactBatchImportRequest) batch = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    g_autofree char *expected_marker = NULL;
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };
    const WyreboxDaemonFactMutationRequest *entries[] = { &insert, &retract };

    g_assert_nonnull (root);
    init_fact_batch_router_mutation (&insert,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT);
    init_fact_batch_router_mutation (&retract,
        WYREBOX_DAEMON_FACT_MUTATION_RETRACT);
    g_assert_true (wyrebox_daemon_fact_batch_import_request_init (&batch,
        entries, G_N_ELEMENTS (entries), &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-1";
    request_frame.caller_identity = "trusted-tool";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "fact-importer";
    request_frame.correlation_id = "correlation-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_FACT_BATCH_IMPORT;
    request_frame.fact_batch_import = &batch;

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, service, NULL,
        NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_SUCCESS);
    g_assert_cmpstr (frame.request_id, ==, "request-1");
    g_assert_cmpstr (frame.correlation_id, ==, "correlation-1");
    g_assert_cmpuint (frame.success.journal_sequence, ==, 2);
    expected_marker = g_strdup_printf ("journal:%" G_GUINT64_FORMAT ":2",
            frame.success.journal_offset);
    g_assert_cmpstr (frame.success.durable_marker, ==, expected_marker);
    g_assert_cmpstr (frame.success.summary, ==,
        "fact_batch_import count=2 scope_id=account-1");

    remove_tree (root);
}

static void
test_request_router_rejects_missing_fact_batch_import_payload (void)
{
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-request-router-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_nonnull (root);

    request_frame.request_id = "request-1";
    request_frame.caller_identity = "trusted-tool";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "fact-importer";
    request_frame.correlation_id = "correlation-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_FACT_BATCH_IMPORT;
    request_frame.fact_batch_import = NULL;

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, service, NULL,
        NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-1");
    g_assert_cmpstr (frame.correlation_id, ==, "correlation-1");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);

    assert_journal_is_empty (root);
    remove_tree (root);
}

static void
test_request_router_rejects_missing_fact_batch_import_service (void)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonFactMutationRequest) insert = { 0 };
    g_auto (WyreboxDaemonFactBatchImportRequest) batch = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };
    const WyreboxDaemonFactMutationRequest *entries[] = { &insert };

    init_fact_batch_router_mutation (&insert,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT);
    g_assert_true (wyrebox_daemon_fact_batch_import_request_init (&batch,
        entries, G_N_ELEMENTS (entries), &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-1";
    request_frame.caller_identity = "trusted-tool";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "fact-importer";
    request_frame.correlation_id = "correlation-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_FACT_BATCH_IMPORT;
    request_frame.fact_batch_import = &batch;

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-1");
    g_assert_cmpstr (frame.correlation_id, ==, "correlation-1");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_rejects_unsupported_operation_with_error_frame (void)
{
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-request-router-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_nonnull (root);

    request_frame.request_id = "request-1";
    request_frame.caller_identity = "skill";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "fact-importer";
    request_frame.correlation_id = "correlation-1";
    request_frame.operation = WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_NONE;

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, service, NULL,
        NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-1");
    g_assert_cmpstr (frame.correlation_id, ==, "correlation-1");
    g_assert_cmpstr (frame.error.request_id, ==, "request-1");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);

    assert_journal_is_empty (root);
    remove_tree (root);
}

static void
test_request_router_rejects_missing_request_id_without_error_frame (void)
{
    const char *args[] = { "mail-1", NULL };
    g_autofree char *root =
        g_dir_make_tmp ("wyrebox-request-router-XXXXXX", NULL);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxJournalWriter) writer = NULL;
    g_autoptr (WyreboxDaemonFactMutationService) service = NULL;
    g_auto (WyreboxDaemonFactMutationRequest) mutation = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_nonnull (root);
    g_assert_true (wyrebox_daemon_fact_mutation_request_init (&mutation,
        WYREBOX_DAEMON_FACT_MUTATION_INSERT,
        "project_mention", "account-1", args, &error));
    g_assert_no_error (error);

    request_frame.request_id = "";
    request_frame.caller_identity = "trusted-tool";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "fact-importer";
    request_frame.correlation_id = "correlation-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_FACT_MUTATION;
    request_frame.fact_mutation = &mutation;

    writer = wyrebox_journal_writer_new (root, &error);
    g_assert_no_error (error);
    service = wyrebox_daemon_fact_mutation_service_new (writer);
    g_assert_nonnull (service);

    g_assert_false (wyrebox_daemon_request_router_route (NULL, service, NULL,
        NULL, NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_NONE);

    assert_journal_is_empty (root);
    remove_tree (root);
}

static void
test_request_router_routes_mailbox_list (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMailboxListService) service = NULL;
    g_auto (WyreboxDaemonMailboxListRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };
    const WyreboxDaemonMailboxListEntry *entry = NULL;

    g_assert_true (wyrebox_daemon_mailbox_list_request_init (&request,
        "account-1", NULL, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-list";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-list-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MAILBOX_LIST;
    request_frame.mailbox_list = &request;

    service = wyrebox_daemon_mailbox_list_service_new (append_fixture_mailboxes,
            &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, service,
        NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_true (was_called);
    g_assert_cmpint (frame.kind, ==,
        WYREBOX_DAEMON_RESPONSE_FRAME_MAILBOX_LIST);
    g_assert_cmpstr (frame.request_id, ==, "request-list");
    g_assert_cmpstr (frame.correlation_id, ==, "imap-list-1");
    g_assert_cmpuint (wyrebox_daemon_mailbox_list_result_get_n_entries
            (&frame.mailbox_list), ==, 2);

    entry = wyrebox_daemon_mailbox_list_result_get_entry (&frame.mailbox_list,
            0);
    g_assert_cmpint (entry->kind, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY);
    g_assert_cmpstr (entry->mailbox_id, ==, "mailbox-inbox");
    entry = wyrebox_daemon_mailbox_list_result_get_entry (&frame.mailbox_list,
            1);
    g_assert_cmpint (entry->kind, ==,
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL);
    g_assert_cmpstr (entry->mailbox_id, ==, "view-project-a");
}

static void
test_request_router_rejects_missing_mailbox_list_payload (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMailboxListService) service = NULL;
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    request_frame.request_id = "request-list";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-list-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MAILBOX_LIST;
    request_frame.mailbox_list = NULL;

    service = wyrebox_daemon_mailbox_list_service_new (append_fixture_mailboxes,
            &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, service,
        NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_false (was_called);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-list");
    g_assert_cmpstr (frame.correlation_id, ==, "imap-list-1");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_rejects_unauthorized_mailbox_list_with_error_frame (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMailboxListService) service = NULL;
    g_auto (WyreboxDaemonMailboxListRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_list_request_init (&request,
        "account-1", NULL, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-list";
    request_frame.caller_identity = "skill";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "fact-importer";
    request_frame.correlation_id = "imap-list-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MAILBOX_LIST;
    request_frame.mailbox_list = &request;

    service = wyrebox_daemon_mailbox_list_service_new (append_fixture_mailboxes,
            &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, service,
        NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_false (was_called);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMISSION_DENIED);
}

static void
test_request_router_rejects_missing_mailbox_list_service (void)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMailboxListRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_list_request_init (&request,
        "account-1", NULL, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-list";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-list-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MAILBOX_LIST;
    request_frame.mailbox_list = &request;

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-list");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_rejects_mailbox_list_account_mismatch (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMailboxListService) service = NULL;
    g_auto (WyreboxDaemonMailboxListRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_list_request_init (&request,
        "account-2", NULL, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-list";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-list-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MAILBOX_LIST;
    request_frame.mailbox_list = &request;

    service = wyrebox_daemon_mailbox_list_service_new (append_fixture_mailboxes,
            &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, service,
        NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_false (was_called);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMISSION_DENIED);
}

static void
test_request_router_rejects_mailbox_list_missing_request_id_without_frame (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMailboxListService) service = NULL;
    g_auto (WyreboxDaemonMailboxListRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_list_request_init (&request,
        "account-1", NULL, &error));
    g_assert_no_error (error);

    request_frame.request_id = "";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-list-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MAILBOX_LIST;
    request_frame.mailbox_list = &request;

    service = wyrebox_daemon_mailbox_list_service_new (append_fixture_mailboxes,
            &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_false (wyrebox_daemon_request_router_route (NULL, NULL, service,
        NULL, NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_assert_false (was_called);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_NONE);
}

static void
test_request_router_converts_silent_mailbox_list_failure_to_error_frame (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMailboxListService) service = NULL;
    g_auto (WyreboxDaemonMailboxListRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_list_request_init (&request,
        "account-1", NULL, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-list";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-list-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MAILBOX_LIST;
    request_frame.mailbox_list = &request;

    service =
        wyrebox_daemon_mailbox_list_service_new (
        fail_mailbox_list_without_error,
        &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, service,
        NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_true (was_called);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_INTERNAL_ERROR);
}

static void
test_request_router_routes_mailbox_select (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMailboxSelectService) service = NULL;
    g_auto (WyreboxDaemonMailboxSelectRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_select_request_init (&request,
        "account-1", "mailbox-inbox", NULL, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-select";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-select-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MAILBOX_SELECT;
    request_frame.mailbox_select = &request;

    service = wyrebox_daemon_mailbox_select_service_new (select_fixture_mailbox,
            &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, NULL,
        service,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_true (was_called);
    g_assert_cmpint (frame.kind, ==,
        WYREBOX_DAEMON_RESPONSE_FRAME_MAILBOX_SELECT);
    g_assert_cmpstr (frame.request_id, ==, "request-select");
    g_assert_cmpstr (frame.correlation_id, ==, "imap-select-1");
    g_assert_cmpstr (frame.mailbox_select.mailbox_id, ==, "mailbox-inbox");
    g_assert_cmpstr (frame.mailbox_select.mailbox_name, ==, "INBOX");
    g_assert_cmpuint (frame.mailbox_select.uid_validity, ==, 77);
    g_assert_cmpuint (frame.mailbox_select.uid_next, ==, 42);
    g_assert_cmpuint (frame.mailbox_select.message_count, ==, 123);
}

static void
test_request_router_routes_mailbox_status (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMailboxSelectService) service = NULL;
    g_auto (WyreboxDaemonMailboxStatusRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_status_request_init (&request,
        "account-1", "mailbox-inbox", NULL, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-status";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-status-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MAILBOX_STATUS;
    request_frame.mailbox_status = &request;

    service = wyrebox_daemon_mailbox_select_service_new (status_fixture_mailbox,
            &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, NULL,
        service,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_true (was_called);
    g_assert_cmpint (frame.kind, ==,
        WYREBOX_DAEMON_RESPONSE_FRAME_MAILBOX_SELECT);
    g_assert_cmpstr (frame.request_id, ==, "request-status");
    g_assert_cmpstr (frame.correlation_id, ==, "imap-status-1");
    g_assert_cmpstr (frame.mailbox_select.mailbox_id, ==, "mailbox-inbox");
    g_assert_cmpstr (frame.mailbox_select.mailbox_name, ==, "INBOX");
    g_assert_cmpuint (frame.mailbox_select.uid_validity, ==, 77);
    g_assert_cmpuint (frame.mailbox_select.uid_next, ==, 42);
    g_assert_cmpuint (frame.mailbox_select.message_count, ==, 123);
}

static void
test_request_router_rejects_missing_mailbox_select_payload (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMailboxSelectService) service = NULL;
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    request_frame.request_id = "request-select";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-select-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MAILBOX_SELECT;
    request_frame.mailbox_select = NULL;

    service = wyrebox_daemon_mailbox_select_service_new (select_fixture_mailbox,
            &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, NULL,
        service,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_false (was_called);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-select");
    g_assert_cmpstr (frame.correlation_id, ==, "imap-select-1");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_rejects_missing_mailbox_select_service (void)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMailboxSelectRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_select_request_init (&request,
        "account-1", "mailbox-inbox", NULL, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-select";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-select-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MAILBOX_SELECT;
    request_frame.mailbox_select = &request;

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-select");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_rejects_missing_mailbox_status_service (void)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMailboxStatusRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_mailbox_status_request_init (&request,
        "account-1", "mailbox-inbox", NULL, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-status";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-status-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MAILBOX_STATUS;
    request_frame.mailbox_status = &request;

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-status");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_routes_message_fetch (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMessageFetchService) service = NULL;
    g_auto (WyreboxDaemonMessageFetchRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_message_fetch_request_init (&request,
        "account-1", "mailbox-inbox",
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY, 77, 42, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-fetch";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-fetch-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MESSAGE_FETCH;
    request_frame.message_fetch = &request;

    service = wyrebox_daemon_message_fetch_service_new (fetch_message_fixture,
            &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL,
        service, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_true (was_called);
    g_assert_cmpint (frame.kind, ==,
        WYREBOX_DAEMON_RESPONSE_FRAME_STREAM_CHUNK);
    g_assert_cmpstr (frame.request_id, ==, "request-fetch");
    g_assert_cmpstr (frame.correlation_id, ==, "imap-fetch-1");
    g_assert_cmpstr (frame.stream_chunk.message_id, ==, "message-1");
    g_assert_cmpuint (frame.stream_chunk.chunk_index, ==, 0);
    g_assert_true (frame.stream_chunk.end_of_stream);
}

static void
test_request_router_rejects_missing_message_fetch_payload (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMessageFetchService) service = NULL;
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    request_frame.request_id = "request-fetch";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-fetch-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MESSAGE_FETCH;
    request_frame.message_fetch = NULL;

    service = wyrebox_daemon_message_fetch_service_new (fetch_message_fixture,
            &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL,
        service, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_false (was_called);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-fetch");
    g_assert_cmpstr (frame.correlation_id, ==, "imap-fetch-1");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_rejects_missing_message_fetch_service (void)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMessageFetchRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_message_fetch_request_init (&request,
        "account-1", "mailbox-inbox",
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY, 77, 42, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-fetch";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-fetch-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MESSAGE_FETCH;
    request_frame.message_fetch = &request;

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-fetch");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_routes_message_search (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMessageSearchService) service = NULL;
    g_auto (WyreboxDaemonMessageSearchRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_message_search_request_init (&request,
        "account-1", "mailbox-inbox",
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY, 77, NULL, 0, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-search";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-search-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MESSAGE_SEARCH;
    request_frame.message_search = &request;

    service =
        wyrebox_daemon_message_search_service_new (search_messages_fixture,
            &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL,
        NULL, service, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_true (was_called);
    g_assert_cmpint (frame.kind, ==,
        WYREBOX_DAEMON_RESPONSE_FRAME_STREAM_CHUNK);
    g_assert_cmpstr (frame.request_id, ==, "request-search");
    g_assert_cmpstr (frame.correlation_id, ==, "imap-search-1");
    g_assert_cmpstr (frame.stream_chunk.query_id, ==, "query-1");
    g_assert_null (frame.stream_chunk.message_id);
    g_assert_true (frame.stream_chunk.end_of_stream);
}

static void
test_request_router_rejects_missing_message_search_payload (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMessageSearchService) service = NULL;
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    request_frame.request_id = "request-search";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-search-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MESSAGE_SEARCH;
    request_frame.message_search = NULL;

    service =
        wyrebox_daemon_message_search_service_new (search_messages_fixture,
            &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL,
        NULL, service, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_false (was_called);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-search");
    g_assert_cmpstr (frame.correlation_id, ==, "imap-search-1");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_rejects_missing_message_search_service (void)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonMessageSearchRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_message_search_request_init (&request,
        "account-1", "mailbox-inbox",
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY, 77, NULL, 0, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-search";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-search-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MESSAGE_SEARCH;
    request_frame.message_search = &request;

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-search");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_routes_delivery_ingestion (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonDeliveryIngestionService) service = NULL;
    g_auto (WyreboxDaemonDeliveryIngestionRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };
    const char *recipients[] = { "alice@example.com", NULL };
    g_autoptr (GBytes) message = g_bytes_new_static ("message-bytes", 12);

    g_assert_true (wyrebox_daemon_delivery_ingestion_request_init (&request,
        "delivery-123", "queue-1", NULL, recipients, message, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-delivery";
    request_frame.caller_identity = "postfix";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "postfix";
    request_frame.correlation_id = "postfix-delivery-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_DELIVERY_INGESTION;
    request_frame.delivery_ingestion = &request;

    service =
        wyrebox_daemon_delivery_ingestion_service_new (ingest_delivery_fixture,
            &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (service, NULL, NULL,
        NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_true (was_called);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_SUCCESS);
    g_assert_cmpstr (frame.request_id, ==, "request-delivery");
    g_assert_cmpstr (frame.correlation_id, ==, "postfix-delivery-1");
    g_assert_cmpstr (frame.success.durable_marker, ==, "journal:8192:9");
}

static void
test_request_router_rejects_missing_delivery_ingestion_payload (void)
{
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonDeliveryIngestionService) service = NULL;
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    service =
        wyrebox_daemon_delivery_ingestion_service_new (ingest_delivery_fixture,
            NULL, NULL);
    g_assert_nonnull (service);

    request_frame.request_id = "request-delivery";
    request_frame.caller_identity = "postfix";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "postfix";
    request_frame.correlation_id = "postfix-delivery-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_DELIVERY_INGESTION;
    request_frame.delivery_ingestion = NULL;

    g_assert_true (wyrebox_daemon_request_router_route (service, NULL, NULL,
        NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-delivery");
    g_assert_cmpstr (frame.correlation_id, ==, "postfix-delivery-1");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_rejects_missing_delivery_ingestion_service (void)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonDeliveryIngestionRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };
    const char *recipients[] = { "alice@example.com", NULL };
    g_autoptr (GBytes) message = g_bytes_new_static ("message-bytes", 12);

    g_assert_true (wyrebox_daemon_delivery_ingestion_request_init (&request,
        "delivery-123", "queue-1", NULL, recipients, message, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-delivery";
    request_frame.caller_identity = "postfix";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "postfix";
    request_frame.correlation_id = "postfix-delivery-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_DELIVERY_INGESTION;
    request_frame.delivery_ingestion = &request;

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-delivery");
    g_assert_cmpstr (frame.correlation_id, ==, "postfix-delivery-1");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_routes_wirelog_predicate_query (void)
{
    gboolean was_called = FALSE;
    const char *bindings[] = { NULL };
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonWirelogPredicateQueryService) service = NULL;
    g_auto (WyreboxDaemonWirelogPredicateQueryRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_wirelog_predicate_query_request_init (
            &request,
            "query-1", "show_in_virtual_folder.v1", "account-1", bindings,
            &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-wirelog-query";
    request_frame.caller_identity = "trusted-tool";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "fact-tool";
    request_frame.correlation_id = "wirelog-query-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_WIRELOG_PREDICATE_QUERY;
    request_frame.wirelog_predicate_query = &request;

    service = wyrebox_daemon_wirelog_predicate_query_service_new
            (query_wirelog_predicate_fixture, &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (route_with_wirelog (service, &request_frame, &frame,
        &error));
    g_assert_no_error (error);
    g_assert_true (was_called);
    g_assert_cmpint (frame.kind, ==,
        WYREBOX_DAEMON_RESPONSE_FRAME_STREAM_CHUNK);
    g_assert_cmpstr (frame.request_id, ==, "request-wirelog-query");
    g_assert_cmpstr (frame.correlation_id, ==, "wirelog-query-1");
    g_assert_cmpstr (frame.stream_chunk.query_id, ==, "query-1");
    g_assert_null (frame.stream_chunk.message_id);
    g_assert_true (frame.stream_chunk.end_of_stream);
}

static void
test_request_router_rejects_missing_wirelog_predicate_query_payload (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonWirelogPredicateQueryService) service = NULL;
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    request_frame.request_id = "request-wirelog-query";
    request_frame.caller_identity = "skill";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "fact-skill";
    request_frame.correlation_id = "wirelog-query-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_WIRELOG_PREDICATE_QUERY;
    request_frame.wirelog_predicate_query = NULL;

    service = wyrebox_daemon_wirelog_predicate_query_service_new
            (query_wirelog_predicate_fixture, &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (route_with_wirelog (service, &request_frame, &frame,
        &error));
    g_assert_no_error (error);
    g_assert_false (was_called);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-wirelog-query");
    g_assert_cmpstr (frame.correlation_id, ==, "wirelog-query-1");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_rejects_missing_wirelog_predicate_query_service (void)
{
    const char *bindings[] = { NULL };
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonWirelogPredicateQueryRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_wirelog_predicate_query_request_init (
            &request,
            "query-1", "show_in_virtual_folder.v1", "account-1", bindings,
            &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-wirelog-query";
    request_frame.caller_identity = "skill";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "fact-skill";
    request_frame.correlation_id = "wirelog-query-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_WIRELOG_PREDICATE_QUERY;
    request_frame.wirelog_predicate_query = &request;

    g_assert_true (route_with_wirelog (NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-wirelog-query");
    g_assert_cmpstr (frame.correlation_id, ==, "wirelog-query-1");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_routes_duckdb_query_template (void)
{
    gboolean was_called = FALSE;
    const char *parameters[] = { "mailbox-inbox", NULL };
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonDuckDBQueryTemplateService) service = NULL;
    g_auto (WyreboxDaemonDuckDBQueryTemplateRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_duckdb_query_template_request_init (&request,
        "query-1", "mailbox.uid_map.v1", "account-1", parameters, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-duckdb-query";
    request_frame.caller_identity = "admin-cli";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "duckdb-tool";
    request_frame.correlation_id = "duckdb-query-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_DUCKDB_QUERY_TEMPLATE;
    request_frame.duckdb_query_template = &request;

    service = wyrebox_daemon_duckdb_query_template_service_new
            (query_duckdb_template_fixture, &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (route_with_duckdb_query_template (service, &request_frame,
        &frame, &error));
    g_assert_no_error (error);
    g_assert_true (was_called);
    g_assert_cmpint (frame.kind, ==,
        WYREBOX_DAEMON_RESPONSE_FRAME_STREAM_CHUNK);
    g_assert_cmpstr (frame.request_id, ==, "request-duckdb-query");
    g_assert_cmpstr (frame.correlation_id, ==, "duckdb-query-1");
    g_assert_cmpstr (frame.stream_chunk.query_id, ==, "query-1");
    g_assert_null (frame.stream_chunk.message_id);
    g_assert_true (frame.stream_chunk.end_of_stream);
}

static void
test_request_router_rejects_missing_duckdb_query_template_payload (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonDuckDBQueryTemplateService) service = NULL;
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    request_frame.request_id = "request-duckdb-query";
    request_frame.caller_identity = "skill";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "duckdb-tool";
    request_frame.correlation_id = "duckdb-query-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_DUCKDB_QUERY_TEMPLATE;
    request_frame.duckdb_query_template = NULL;

    service = wyrebox_daemon_duckdb_query_template_service_new
            (query_duckdb_template_fixture, &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (route_with_duckdb_query_template (service, &request_frame,
        &frame, &error));
    g_assert_no_error (error);
    g_assert_false (was_called);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-duckdb-query");
    g_assert_cmpstr (frame.correlation_id, ==, "duckdb-query-1");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_rejects_missing_duckdb_query_template_service (void)
{
    const char *parameters[] = { NULL };
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonDuckDBQueryTemplateRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_duckdb_query_template_request_init (&request,
        "query-1", "mailbox.uid_map.v1", "account-1", parameters, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-duckdb-query";
    request_frame.caller_identity = "admin-cli";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "duckdb-tool";
    request_frame.correlation_id = "duckdb-query-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_DUCKDB_QUERY_TEMPLATE;
    request_frame.duckdb_query_template = &request;

    g_assert_true (route_with_duckdb_query_template (NULL, &request_frame,
        &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-duckdb-query");
    g_assert_cmpstr (frame.correlation_id, ==, "duckdb-query-1");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_routes_flag_keyword_update (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonFlagKeywordUpdateService) service = NULL;
    g_auto (WyreboxDaemonFlagKeywordUpdateRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };
    const char *system_flags[] = { "\\Seen", NULL };
    const char *user_keywords[] = { "project", NULL };

    g_assert_true (wyrebox_daemon_flag_keyword_update_request_init (&request,
        "account-1",
        "mailbox-inbox",
        77,
        42,
        WYREBOX_DAEMON_FLAG_KEYWORD_UPDATE_MODE_SET,
        system_flags, user_keywords, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-flag-keyword";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-flag-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_FLAG_KEYWORD_UPDATE;
    request_frame.flag_keyword_update = &request;

    service =
        wyrebox_daemon_flag_keyword_update_service_new
            (update_flag_keyword_fixture, &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL,
        NULL, NULL, service, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_true (was_called);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_SUCCESS);
    g_assert_cmpstr (frame.request_id, ==, "request-flag-keyword");
    g_assert_cmpstr (frame.correlation_id, ==, "imap-flag-1");
    g_assert_cmpstr (frame.success.summary, ==, "flag_keyword_update mode=set");
}

static void
test_request_router_rejects_missing_flag_keyword_update_payload (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonFlagKeywordUpdateService) service = NULL;
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    service = wyrebox_daemon_flag_keyword_update_service_new
            (update_flag_keyword_fixture, &was_called, NULL);
    g_assert_nonnull (service);

    request_frame.request_id = "request-flag-keyword";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-flag-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_FLAG_KEYWORD_UPDATE;
    request_frame.flag_keyword_update = NULL;

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL,
        NULL, NULL, service, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_false (was_called);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-flag-keyword");
    g_assert_cmpstr (frame.correlation_id, ==, "imap-flag-1");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_rejects_missing_flag_keyword_update_service (void)
{
    g_autoptr (GError) error = NULL;
    g_auto (WyreboxDaemonFlagKeywordUpdateRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    const char *system_flags[] = { "\\Seen", NULL };
    const char *user_keywords[] = { "project", NULL };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_flag_keyword_update_request_init (&request,
        "account-1",
        "mailbox-inbox",
        77,
        42,
        WYREBOX_DAEMON_FLAG_KEYWORD_UPDATE_MODE_SET,
        system_flags, user_keywords, &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-flag-keyword";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-flag-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_FLAG_KEYWORD_UPDATE;
    request_frame.flag_keyword_update = &request;

    g_assert_true (wyrebox_daemon_request_router_route (NULL, NULL, NULL, NULL,
        NULL, NULL, NULL, &request_frame, &frame, &error));
    g_assert_no_error (error);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_ERROR);
    g_assert_cmpstr (frame.request_id, ==, "request-flag-keyword");
    g_assert_cmpstr (frame.correlation_id, ==, "imap-flag-1");
    g_assert_cmpint (frame.error.error_class, ==,
        WYREBOX_DAEMON_ERROR_PERMANENT_FAILURE);
}

static void
test_request_router_routes_memberships_expunge (void)
{
    guint64 uids[] = { 1, 2 };
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMembershipsExpungeService) service = NULL;
    g_auto (WyreboxDaemonMembershipsExpungeRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_memberships_expunge_request_init (&request,
        "account-1", "mbox", 77, uids, G_N_ELEMENTS (uids), &error));
    g_assert_no_error (error);

    request_frame.request_id = "request-expunge";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-expunge-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MEMBERSHIPS_EXPUNGE;
    request_frame.memberships_expunge = &request;

    service = wyrebox_daemon_memberships_expunge_service_new
            (expunge_memberships_fixture, &was_called, NULL);
    g_assert_nonnull (service);

    g_assert_true (route_with_memberships_expunge (service, &request_frame,
        &frame, &error));
    g_assert_no_error (error);
    g_assert_true (was_called);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_SUCCESS);
}

static void
test_request_router_routes_memberships_copy (void)
{
    guint64 uids[] = { 1 };
    gboolean was_called = FALSE;
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMembershipsCopyMoveService) service = NULL;
    g_auto (WyreboxDaemonMembershipsCopyMoveRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_memberships_copy_move_request_init (&request,
        "account-1", "inbox:account-1",
        WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY, 1, "inbox:account-1", 1,
        uids, G_N_ELEMENTS (uids), &error));

    request_frame.request_id = "request-copy";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-copy-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MEMBERSHIPS_COPY;
    request_frame.memberships_copy_move = &request;

    service = wyrebox_daemon_memberships_copy_move_service_new
            (copy_move_memberships_fixture, &was_called, NULL);
    g_assert_true (route_with_memberships_copy (service, &request_frame, &frame,
        &error));
    g_assert_true (was_called);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_SUCCESS);
}

static void
test_request_router_routes_message_append (void)
{
    gboolean was_called = FALSE;
    g_autoptr (GBytes) message = g_bytes_new_static ("a", 1);
    g_autoptr (GError) error = NULL;
    g_autoptr (WyreboxDaemonMessageAppendService) service = NULL;
    g_auto (WyreboxDaemonMessageAppendRequest) request = { 0 };
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    WyreboxDaemonDecodedRequestFrame request_frame = { 0 };

    g_assert_true (wyrebox_daemon_message_append_request_init (&request,
        "account-1", "inbox:account-1", 1, message, 0, NULL, NULL, &error));

    request_frame.request_id = "request-append";
    request_frame.caller_identity = "dovecot";
    request_frame.account_identity = "account-1";
    request_frame.tool_identity = "dovecot-storage";
    request_frame.correlation_id = "imap-append-1";
    request_frame.operation =
        WYREBOX_DAEMON_REQUEST_FRAME_OPERATION_MESSAGE_APPEND;
    request_frame.message_append = &request;

    service = wyrebox_daemon_message_append_service_new (append_message_fixture,
            &was_called, NULL);
    g_assert_true (route_with_message_append (service, &request_frame, &frame,
        &error));
    g_assert_true (was_called);
    g_assert_cmpint (frame.kind, ==, WYREBOX_DAEMON_RESPONSE_FRAME_SUCCESS);
}

int
main (int argc, char **argv)
{
    g_test_init (&argc, &argv, NULL);

    g_test_add_func ("/daemon-api/request-router/routes-fact-mutation",
        test_request_router_routes_fact_mutation);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-unauthorized-fact-mutation-with-error-frame",
        test_request_router_rejects_unauthorized_fact_mutation_with_error_frame);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-fact-mutation-payload",
        test_request_router_rejects_missing_fact_mutation_payload);
    g_test_add_func ("/daemon-api/request-router/routes-fact-batch-import",
        test_request_router_routes_fact_batch_import);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-fact-batch-import-payload",
        test_request_router_rejects_missing_fact_batch_import_payload);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-fact-batch-import-service",
        test_request_router_rejects_missing_fact_batch_import_service);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-unsupported-operation-with-error-frame",
        test_request_router_rejects_unsupported_operation_with_error_frame);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-request-id-without-error-frame",
        test_request_router_rejects_missing_request_id_without_error_frame);
    g_test_add_func ("/daemon-api/request-router/routes-mailbox-list",
        test_request_router_routes_mailbox_list);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-mailbox-list-payload",
        test_request_router_rejects_missing_mailbox_list_payload);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-unauthorized-mailbox-list-with-error-frame",
        test_request_router_rejects_unauthorized_mailbox_list_with_error_frame);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-mailbox-list-service",
        test_request_router_rejects_missing_mailbox_list_service);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-mailbox-list-account-mismatch",
        test_request_router_rejects_mailbox_list_account_mismatch);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-mailbox-list-missing-request-id-without-frame",
        test_request_router_rejects_mailbox_list_missing_request_id_without_frame);
    g_test_add_func ("/daemon-api/request-router/"
        "converts-silent-mailbox-list-failure-to-error-frame",
        test_request_router_converts_silent_mailbox_list_failure_to_error_frame);
    g_test_add_func ("/daemon-api/request-router/routes-mailbox-select",
        test_request_router_routes_mailbox_select);
    g_test_add_func ("/daemon-api/request-router/routes-mailbox-status",
        test_request_router_routes_mailbox_status);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-mailbox-select-payload",
        test_request_router_rejects_missing_mailbox_select_payload);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-mailbox-select-service",
        test_request_router_rejects_missing_mailbox_select_service);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-mailbox-status-service",
        test_request_router_rejects_missing_mailbox_status_service);
    g_test_add_func ("/daemon-api/request-router/routes-message-fetch",
        test_request_router_routes_message_fetch);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-message-fetch-payload",
        test_request_router_rejects_missing_message_fetch_payload);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-message-fetch-service",
        test_request_router_rejects_missing_message_fetch_service);
    g_test_add_func ("/daemon-api/request-router/routes-message-search",
        test_request_router_routes_message_search);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-message-search-payload",
        test_request_router_rejects_missing_message_search_payload);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-message-search-service",
        test_request_router_rejects_missing_message_search_service);
    g_test_add_func ("/daemon-api/request-router/routes-mail-event-stream",
        test_request_router_routes_mail_event_stream);
    g_test_add_func
    (
        "/daemon-api/request-router/maps-mail-event-stream-denial-to-error-frame",
        test_request_router_maps_mail_event_stream_denial_to_error_frame);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-mail-event-stream-payload",
        test_request_router_rejects_missing_mail_event_stream_payload);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-mail-event-stream-service",
        test_request_router_rejects_missing_mail_event_stream_service);
    g_test_add_func ("/daemon-api/request-router/routes-delivery-ingestion",
        test_request_router_routes_delivery_ingestion);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-delivery-ingestion-payload",
        test_request_router_rejects_missing_delivery_ingestion_payload);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-delivery-ingestion-service",
        test_request_router_rejects_missing_delivery_ingestion_service);
    g_test_add_func (
        "/daemon-api/request-router/routes-wirelog-predicate-query",
        test_request_router_routes_wirelog_predicate_query);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-wirelog-predicate-query-payload",
        test_request_router_rejects_missing_wirelog_predicate_query_payload);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-wirelog-predicate-query-service",
        test_request_router_rejects_missing_wirelog_predicate_query_service);
    g_test_add_func ("/daemon-api/request-router/routes-duckdb-query-template",
        test_request_router_routes_duckdb_query_template);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-duckdb-query-template-payload",
        test_request_router_rejects_missing_duckdb_query_template_payload);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-duckdb-query-template-service",
        test_request_router_rejects_missing_duckdb_query_template_service);
    g_test_add_func ("/daemon-api/request-router/routes-flag-keyword-update",
        test_request_router_routes_flag_keyword_update);
    g_test_add_func ("/daemon-api/request-router/routes-memberships-expunge",
        test_request_router_routes_memberships_expunge);
    g_test_add_func ("/daemon-api/request-router/routes-memberships-copy",
        test_request_router_routes_memberships_copy);
    g_test_add_func ("/daemon-api/request-router/routes-message-append",
        test_request_router_routes_message_append);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-flag-keyword-update-payload",
        test_request_router_rejects_missing_flag_keyword_update_payload);
    g_test_add_func ("/daemon-api/request-router/"
        "rejects-missing-flag-keyword-update-service",
        test_request_router_rejects_missing_flag_keyword_update_service);

    return g_test_run ();
}
