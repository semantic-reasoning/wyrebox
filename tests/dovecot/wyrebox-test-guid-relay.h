#pragma once

#include <glib.h>

/* *INDENT-OFF* */
G_BEGIN_DECLS

/*
 * A test-only Unix socket relay between a WyreBox client and wyreboxd. Every
 * request is forwarded unchanged. In each SELECT or STATUS response the
 * relay replaces mailboxGuid with @mailbox_guid; every other response frame
 * is forwarded byte for byte. This simulates a daemon that predates mailbox
 * identities ("") or one that reports a non-canonical GUID.
 *
 * The relay serves one request per connection, as the daemon client sends,
 * on its own thread until wyrebox_test_guid_relay_free().
 */
typedef struct _WyreboxTestGuidRelay WyreboxTestGuidRelay;

/*
 * Returns: (transfer full): a relay listening on @listen_path that forwards
 * to @upstream_path. Aborts the test on failure.
 */
WyreboxTestGuidRelay *wyrebox_test_guid_relay_new (const char *listen_path,
    const char *upstream_path, const char *mailbox_guid);

/* Stops the relay thread and removes the listening socket. */
void wyrebox_test_guid_relay_free (WyreboxTestGuidRelay *relay);

G_DEFINE_AUTOPTR_CLEANUP_FUNC (WyreboxTestGuidRelay,
    wyrebox_test_guid_relay_free)

G_END_DECLS
/* *INDENT-ON* */
