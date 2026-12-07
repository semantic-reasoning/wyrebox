#include "wyrebox-test-guid-relay.h"

#include "wyrebox-daemon-capnp-codec.h"
#include "wyrebox-daemon-frame-io.h"

#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>
#include <glib/gstdio.h>

struct _WyreboxTestGuidRelay
{
    char *listen_path;
    char *upstream_path;
    char *mailbox_guid;
    GSocketListener *listener;
    GCancellable *cancellable;
    GThread *thread;
};

/* Replaces the GUID of a SELECT or STATUS response; other frames pass. */
static GBytes *
rewrite_response (WyreboxTestGuidRelay *relay, GBytes *response)
{
    g_auto (WyreboxDaemonResponseFrame) frame = { 0 };
    g_autoptr (GError) error = NULL;
    GBytes *rewritten;

    if (!wyrebox_daemon_capnp_codec_decode_response_frame (response, &frame,
        NULL) || frame.kind != WYREBOX_DAEMON_RESPONSE_FRAME_MAILBOX_SELECT)
        return g_bytes_ref (response);

    g_free (frame.mailbox_select.mailbox_guid);
    frame.mailbox_select.mailbox_guid = g_strdup (relay->mailbox_guid);
    rewritten = wyrebox_daemon_capnp_codec_encode_response_frame (&frame,
            NULL, &error);
    g_assert_no_error (error);
    return rewritten;
}

static void
relay_one (WyreboxTestGuidRelay *relay, GSocketConnection *client)
{
    g_autoptr (GSocketClient) socket_client = g_socket_client_new ();
    g_autoptr (GSocketAddress) address =
        g_unix_socket_address_new (relay->upstream_path);
    g_autoptr (GSocketConnection) upstream = NULL;
    g_autoptr (GBytes) request = NULL;
    g_autoptr (GBytes) response = NULL;
    g_autoptr (GBytes) rewritten = NULL;
    g_autoptr (GError) error = NULL;
    GInputStream *client_in =
        g_io_stream_get_input_stream (G_IO_STREAM (client));
    GOutputStream *client_out =
        g_io_stream_get_output_stream (G_IO_STREAM (client));
    gsize size = 0;
    const guint8 *data;

    request = wyrebox_daemon_frame_io_read_payload (client_in, &error);
    if (request == NULL)
        return;

    upstream = g_socket_client_connect (socket_client,
            G_SOCKET_CONNECTABLE (address), NULL, &error);
    if (upstream == NULL)
        return;
    data = g_bytes_get_data (request, &size);
    if (!wyrebox_daemon_frame_io_write_payload (
            g_io_stream_get_output_stream (G_IO_STREAM (upstream)), data, size,
            &error) ||
        !g_socket_shutdown (g_socket_connection_get_socket (upstream), FALSE,
        TRUE, &error))
        return;

    response = wyrebox_daemon_frame_io_read_payload (
        g_io_stream_get_input_stream (G_IO_STREAM (upstream)), &error);
    if (response == NULL)
        return;

    rewritten = rewrite_response (relay, response);
    data = g_bytes_get_data (rewritten, &size);
    (void)wyrebox_daemon_frame_io_write_payload (client_out, data, size,
        NULL);
}

static gpointer
relay_thread (gpointer user_data)
{
    WyreboxTestGuidRelay *relay = user_data;

    for (;;) {
        g_autoptr (GSocketConnection) client = NULL;

        client = g_socket_listener_accept (relay->listener, NULL,
                relay->cancellable, NULL);
        if (client == NULL)
            break;
        relay_one (relay, client);
        (void)g_io_stream_close (G_IO_STREAM (client), NULL, NULL);
    }

    return NULL;
}

WyreboxTestGuidRelay *
wyrebox_test_guid_relay_new (const char *listen_path,
    const char *upstream_path, const char *mailbox_guid)
{
    WyreboxTestGuidRelay *relay = g_new0 (WyreboxTestGuidRelay, 1);
    g_autoptr (GSocketAddress) address =
        g_unix_socket_address_new (listen_path);
    g_autoptr (GError) error = NULL;

    relay->listen_path = g_strdup (listen_path);
    relay->upstream_path = g_strdup (upstream_path);
    relay->mailbox_guid = g_strdup (mailbox_guid);
    relay->listener = g_socket_listener_new ();
    relay->cancellable = g_cancellable_new ();
    g_assert_true (g_socket_listener_add_address (relay->listener, address,
        G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_DEFAULT, NULL, NULL,
        &error));
    g_assert_no_error (error);
    relay->thread = g_thread_new ("guid-relay", relay_thread, relay);
    return relay;
}

void
wyrebox_test_guid_relay_free (WyreboxTestGuidRelay *relay)
{
    if (relay == NULL)
        return;

    g_cancellable_cancel (relay->cancellable);
    g_thread_join (relay->thread);
    g_socket_listener_close (relay->listener);
    (void)g_remove (relay->listen_path);
    g_clear_object (&relay->listener);
    g_clear_object (&relay->cancellable);
    g_free (relay->listen_path);
    g_free (relay->upstream_path);
    g_free (relay->mailbox_guid);
    g_free (relay);
}
