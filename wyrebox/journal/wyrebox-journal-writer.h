#pragma once

#include <glib-object.h>

G_BEGIN_DECLS
#define WYREBOX_TYPE_JOURNAL_WRITER (wyrebox_journal_writer_get_type())
G_DECLARE_FINAL_TYPE (WyreboxJournalWriter,
    wyrebox_journal_writer, WYREBOX, JOURNAL_WRITER, GObject)
typedef enum
{
    WYREBOX_JOURNAL_EVENT_MESSAGE_DELIVERED,
    WYREBOX_JOURNAL_EVENT_FLAG_CHANGED,
    WYREBOX_JOURNAL_EVENT_KEYWORD_CHANGED,
    WYREBOX_JOURNAL_EVENT_FACT_INSERTED,
    WYREBOX_JOURNAL_EVENT_FACT_RETRACTED,
    WYREBOX_JOURNAL_EVENT_DERIVED_VIEW_MEMBERSHIP_CHANGED,
    WYREBOX_JOURNAL_EVENT_DAEMON_AUDIT_RECORDED,
    WYREBOX_JOURNAL_EVENT_FACTS_EXTRACTED,
    WYREBOX_JOURNAL_EVENT_MEMBERSHIPS_EXPUNGED,
    WYREBOX_JOURNAL_EVENT_MEMBERSHIPS_COPIED,
    WYREBOX_JOURNAL_EVENT_MEMBERSHIPS_MOVED,
    WYREBOX_JOURNAL_EVENT_MESSAGE_APPENDED,
    WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED,

    /*
     * The highest valid event type. An alias, not a separate value: valid
     * types are MESSAGE_DELIVERED..LAST. Append new types before this line
     * and point LAST at them.
     */
    WYREBOX_JOURNAL_EVENT_LAST =
        WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED,
} WyreboxJournalEventType;

const char *wyrebox_journal_event_type_to_string (WyreboxJournalEventType
    event_type);

WyreboxJournalWriter *wyrebox_journal_writer_new (const char
    *journal_root_dir, GError **error);

/*
 * Explicitly mutates the active journal segment by truncating one
 * trailing torn suffix. This succeeds only for a partial record header or
 * partial record after at least one committed record. Clean, missing,
 * empty, checksum-corrupt, and structurally invalid segments fail and are
 * preserved.
 */
gboolean wyrebox_journal_writer_recover_torn_suffix (const char
    *journal_root_dir,
    guint64 *out_safe_end_offset,
    guint64 *out_last_safe_sequence, GError **error);

typedef gboolean (*WyreboxJournalWriterGuardedAppendFunc) (const char
    *journal_root_dir,
    gpointer user_data,
    GBytes **out_payload,
    guint64 *out_offset, guint64 *out_sequence, GError **error);

typedef gboolean (*WyreboxJournalWriterTestAppendHook) (const char
    *journal_root_dir, gpointer user_data, GError **error);

void wyrebox_journal_writer_set_test_append_hook (WyreboxJournalWriter
    *self,
    WyreboxJournalWriterTestAppendHook hook,
    gpointer user_data, GDestroyNotify destroy_notify);

gboolean wyrebox_journal_writer_append_guarded (WyreboxJournalWriter
    *self,
    WyreboxJournalEventType event_type,
    WyreboxJournalWriterGuardedAppendFunc callback,
    gpointer user_data,
    guint64 *out_offset, guint64 *out_sequence, GError **error);

gboolean wyrebox_journal_writer_append (WyreboxJournalWriter *self,
    WyreboxJournalEventType event_type,
    GBytes *payload,
    guint64 *out_offset, guint64 *out_sequence, GError **error);

/*
 * Returns the segment offset just past the last record this writer has
 * written and fsynced, or the segment size when the writer was opened.
 * Bytes of a failed or in-progress append are never included. Safe to call
 * from any thread; it serializes with appends, so it must not be called while
 * the append lock is held, such as from a
 * WyreboxJournalWriterGuardedAppendFunc or the test append hook.
 */
guint64 wyrebox_journal_writer_get_durable_end (WyreboxJournalWriter *self);

G_END_DECLS
