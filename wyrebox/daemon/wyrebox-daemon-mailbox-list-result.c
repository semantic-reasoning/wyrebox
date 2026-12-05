#include "wyrebox-daemon-mailbox-list-result.h"

#include <gio/gio.h>
#include <string.h>

static gboolean
validate_required_text (const char *value,
    const char *field_name, GError **error)
{
    if (value == NULL || *value == '\0') {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_ARGUMENT, "mailbox LIST %s is required",
            field_name);
        return FALSE;
    }

    for (const char *cursor = value; *cursor != '\0'; cursor++) {
        if (g_ascii_iscntrl (*cursor)) {
            g_set_error (error,
                G_IO_ERROR,
                G_IO_ERROR_INVALID_ARGUMENT,
                "mailbox LIST %s must not contain control characters",
                field_name);
            return FALSE;
        }
    }

    return TRUE;
}

static gboolean
validate_optional_text (const char *value,
    const char *field_name, GError **error)
{
    if (value == NULL || *value == '\0')
        return TRUE;

    for (const char *cursor = value; *cursor != '\0'; cursor++) {
        if (g_ascii_iscntrl (*cursor)) {
            g_set_error (error,
                G_IO_ERROR,
                G_IO_ERROR_INVALID_ARGUMENT,
                "mailbox LIST %s must not contain control characters",
                field_name);
            return FALSE;
        }
    }

    return TRUE;
}

static gboolean
validate_guid_text (const char *value, GError **error)
{
    if (value == NULL)
        return TRUE;

    if (!g_utf8_validate (value, -1, NULL)) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_ARGUMENT,
            "mailbox LIST mailbox_guid must be valid UTF-8");
        return FALSE;
    }

    return validate_optional_text (value, "mailbox_guid", error);
}

static gboolean
validate_hierarchy_delimiter (const char *value, GError **error)
{
    if (value == NULL || *value == '\0') {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_ARGUMENT,
            "mailbox LIST hierarchy_delimiter is required");
        return FALSE;
    }

    if (value[1] != '\0' || g_ascii_iscntrl (value[0])) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_ARGUMENT,
            "mailbox LIST hierarchy_delimiter must be a single non-control character");
        return FALSE;
    }

    return TRUE;
}

static gboolean
validate_entry_kind (WyreboxDaemonMailboxListEntryKind kind, GError **error)
{
    switch (kind) {
    case WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY:
    case WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_VIRTUAL:
        return TRUE;
    default:
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_ARGUMENT, "mailbox LIST entry kind is invalid");
        return FALSE;
    }
}

static gboolean
validate_child_state (WyreboxDaemonMailboxListChildState child_state,
    GError **error)
{
    switch (child_state) {
    case WYREBOX_DAEMON_MAILBOX_LIST_CHILD_STATE_UNKNOWN:
    case WYREBOX_DAEMON_MAILBOX_LIST_CHILD_STATE_HAS_CHILDREN:
    case WYREBOX_DAEMON_MAILBOX_LIST_CHILD_STATE_HAS_NO_CHILDREN:
        return TRUE;
    default:
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_ARGUMENT, "mailbox LIST child state is invalid");
        return FALSE;
    }
}

static void
free_entry_pointer (gpointer data)
{
    WyreboxDaemonMailboxListEntry *entry = data;

    wyrebox_daemon_mailbox_list_entry_clear (entry);
    g_free (entry);
}

void
wyrebox_daemon_mailbox_list_entry_clear (WyreboxDaemonMailboxListEntry *entry)
{
    if (entry == NULL)
        return;

    g_clear_pointer (&entry->mailbox_id, g_free);
    g_clear_pointer (&entry->mailbox_name, g_free);
    g_clear_pointer (&entry->mailbox_guid, g_free);
    g_clear_pointer (&entry->hierarchy_delimiter, g_free);
    g_clear_pointer (&entry->special_use, g_free);
    entry->kind = WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY;
    entry->is_selectable = FALSE;
    entry->child_state = WYREBOX_DAEMON_MAILBOX_LIST_CHILD_STATE_UNKNOWN;
}

gboolean
wyrebox_daemon_mailbox_list_entry_init (WyreboxDaemonMailboxListEntry *entry,
    WyreboxDaemonMailboxListEntryKind kind,
    const char *mailbox_id,
    const char *mailbox_name,
    const char *mailbox_guid,
    const char *hierarchy_delimiter,
    const char *special_use,
    gboolean is_selectable,
    WyreboxDaemonMailboxListChildState child_state, GError **error)
{
    g_auto (WyreboxDaemonMailboxListEntry) next = { 0 };

    g_return_val_if_fail (entry != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    if (!validate_entry_kind (kind, error))
        return FALSE;

    if (!validate_required_text (mailbox_id, "mailbox_id", error))
        return FALSE;

    if (!validate_required_text (mailbox_name, "mailbox_name", error))
        return FALSE;

    if (!validate_guid_text (mailbox_guid, error))
        return FALSE;

    if (!validate_hierarchy_delimiter (hierarchy_delimiter, error))
        return FALSE;

    if (!validate_optional_text (special_use, "special_use", error))
        return FALSE;

    if (!validate_child_state (child_state, error))
        return FALSE;

    next.kind = kind;
    next.mailbox_id = g_strdup (mailbox_id);
    next.mailbox_name = g_strdup (mailbox_name);
    next.mailbox_guid = g_strdup (mailbox_guid != NULL ? mailbox_guid : "");
    next.hierarchy_delimiter = g_strdup (hierarchy_delimiter);
    if (special_use != NULL && *special_use != '\0')
        next.special_use = g_strdup (special_use);
    next.is_selectable = is_selectable;
    next.child_state = child_state;

    wyrebox_daemon_mailbox_list_entry_clear (entry);
    *entry = next;
    next.mailbox_id = NULL;
    next.mailbox_name = NULL;
    next.mailbox_guid = NULL;
    next.hierarchy_delimiter = NULL;
    next.special_use = NULL;

    return TRUE;
}

void
wyrebox_daemon_mailbox_list_result_clear (WyreboxDaemonMailboxListResult
    *result)
{
    if (result == NULL)
        return;

    g_clear_pointer (&result->entries, g_ptr_array_unref);
}

void
wyrebox_daemon_mailbox_list_result_init_empty (WyreboxDaemonMailboxListResult
    *result)
{
    g_return_if_fail (result != NULL);

    wyrebox_daemon_mailbox_list_result_clear (result);
    result->entries = g_ptr_array_new_with_free_func (free_entry_pointer);
}

gboolean
wyrebox_daemon_mailbox_list_result_append_entry (WyreboxDaemonMailboxListResult
    *result,
    WyreboxDaemonMailboxListEntryKind kind,
    const char *mailbox_id,
    const char *mailbox_name,
    const char *mailbox_guid,
    const char *hierarchy_delimiter,
    const char *special_use,
    gboolean is_selectable,
    WyreboxDaemonMailboxListChildState child_state, GError **error)
{
    g_auto (WyreboxDaemonMailboxListEntry) next = { 0 };
    WyreboxDaemonMailboxListEntry *entry = NULL;

    g_return_val_if_fail (result != NULL, FALSE);
    g_return_val_if_fail (result->entries != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    if (!wyrebox_daemon_mailbox_list_entry_init (&next, kind,
        mailbox_id, mailbox_name, mailbox_guid, hierarchy_delimiter,
        special_use, is_selectable, child_state, error))
        return FALSE;

    entry = g_new0 (WyreboxDaemonMailboxListEntry, 1);
    *entry = next;
    next.mailbox_id = NULL;
    next.mailbox_name = NULL;
    next.mailbox_guid = NULL;
    next.hierarchy_delimiter = NULL;
    next.special_use = NULL;

    g_ptr_array_add (result->entries, entry);
    return TRUE;
}

guint
wyrebox_daemon_mailbox_list_result_get_n_entries (const
    WyreboxDaemonMailboxListResult *result)
{
    if (result == NULL || result->entries == NULL)
        return 0;

    return result->entries->len;
}

const WyreboxDaemonMailboxListEntry *
wyrebox_daemon_mailbox_list_result_get_entry (const
    WyreboxDaemonMailboxListResult *result, guint index)
{
    g_return_val_if_fail (result != NULL, NULL);
    g_return_val_if_fail (result->entries != NULL, NULL);
    g_return_val_if_fail (index < result->entries->len, NULL);

    return g_ptr_array_index (result->entries, index);
}

gboolean
wyrebox_daemon_mailbox_list_result_init_from_delivery_projection
    (WyreboxDaemonMailboxListResult *result,
    const WyreboxDeliveryProjectionList *projection, GError **error)
{
    g_auto (WyreboxDaemonMailboxListResult) next = { 0 };

    g_return_val_if_fail (result != NULL, FALSE);
    g_return_val_if_fail (projection != NULL, FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    if (projection->records == NULL) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_ARGUMENT,
            "mailbox LIST projection requires initialized delivery records");
        return FALSE;
    }

    wyrebox_daemon_mailbox_list_result_init_empty (&next);

    if (projection->records->len > 0) {
        if (!wyrebox_daemon_mailbox_list_result_append_entry (&next,
            WYREBOX_DAEMON_MAILBOX_LIST_ENTRY_ORDINARY,
            "mailbox-inbox", "INBOX", NULL, "/", "\\Inbox", TRUE,
            WYREBOX_DAEMON_MAILBOX_LIST_CHILD_STATE_HAS_NO_CHILDREN, error))
            return FALSE;
    }

    wyrebox_daemon_mailbox_list_result_clear (result);
    *result = next;
    next.entries = NULL;

    return TRUE;
}
