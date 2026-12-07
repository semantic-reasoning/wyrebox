#pragma once

#include <glib.h>

/* *INDENT-OFF* */
G_BEGIN_DECLS

/*
 * Returns TRUE when @text is canonical UUIDv7 text: exactly 36 characters,
 * hyphens at offsets 8, 13, 18, and 23, lowercase hexadecimal elsewhere,
 * version 7, and the RFC 9562 variant (8, 9, a, or b at offset 19). The nil
 * and max UUIDs are rejected. @text may be NULL.
 *
 * Part of the daemon-client library so that the Dovecot plugin can apply
 * the same rule as the journal (ADR 0008). Does not use libchronoid.
 */
gboolean wyrebox_mailbox_guid_text_is_valid (const char *text);

G_END_DECLS
/* *INDENT-ON* */
