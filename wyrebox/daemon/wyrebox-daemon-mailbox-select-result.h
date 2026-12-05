#pragma once

#include "wyrebox-daemon-mailbox-list-result.h"

#include <glib-object.h>

/* *INDENT-OFF* */
G_BEGIN_DECLS

typedef struct
{
  /*
   * Strings are owned by the result and are released by clear().
   * For virtual mailboxes, mailbox_id carries the stable WyreBox view_id.
   * mailbox_guid is the daemon-minted GUID (ADR 0008). It is never NULL
   * after a successful init, but NULL in a zeroed or cleared struct, and it
   * is empty when the response came from a daemon without mailbox
   * identities; readers treat NULL and empty alike.
   */
  WyreboxDaemonMailboxListEntryKind kind;
  char *mailbox_id;
  char *mailbox_name;
  char *mailbox_guid;
  guint32 uid_validity;
  guint32 uid_next;
  guint32 message_count;
} WyreboxDaemonMailboxSelectResult;

void wyrebox_daemon_mailbox_select_result_clear (
    WyreboxDaemonMailboxSelectResult *result);

G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (WyreboxDaemonMailboxSelectResult,
    wyrebox_daemon_mailbox_select_result_clear)

/*
 * Initializes @result from borrowed arguments and deep-copies the strings.
 * @mailbox_guid is (nullable): NULL is stored as "". It is not checked as a
 * UUID here; the daemon validates the GUIDs it produces and readers check the
 * GUIDs they consume. Fails with G_IO_ERROR_INVALID_ARGUMENT for a missing id
 * or name, control characters or invalid UTF-8 in the GUID, or a zero
 * UIDVALIDITY or UIDNEXT. On failure, leaves @result unchanged.
 */
gboolean wyrebox_daemon_mailbox_select_result_init (
    WyreboxDaemonMailboxSelectResult *result,
    WyreboxDaemonMailboxListEntryKind kind,
    const char *mailbox_id,
    const char *mailbox_name,
    const char *mailbox_guid,
    guint32 uid_validity,
    guint32 uid_next,
    guint32 message_count,
    GError **error);

G_END_DECLS
/* *INDENT-ON* */
