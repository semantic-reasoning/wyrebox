#include "wyrebox-mailbox-identity-minter.h"

#include "wyrebox-journal-reader.h"

#include <gio/gio.h>
#include <string.h>

struct _WyreboxMailboxIdentityMinter
{
    GObject parent_instance;

    WyreboxJournalWriter *journal_writer;
    WyreboxMailboxGuidGeneratorFunc generator;
    gpointer generator_data;
    GDestroyNotify generator_destroy;
    /* Set by the constructor, then read-only. */
    guint64 rebuild_end;

    /*
     * Guards every field below and serializes minting.
     */
    GMutex mint_lock;
    /* Registry key (see registry_key()) -> IdentityEntry. */
    GHashTable *guid_by_key;
    /* Set of every registered GUID. */
    GHashTable *guids;
    gboolean append_failure_logged;
};

/* The first identity record of a key. */
typedef struct
{
    gchar *guid;
    guint64 journal_offset;
    guint64 journal_sequence;
} IdentityEntry;

static void
identity_entry_free (gpointer data)
{
    IdentityEntry *entry = data;

    g_free (entry->guid);
    g_free (entry);
}

G_DEFINE_FINAL_TYPE (WyreboxMailboxIdentityMinter,
    wyrebox_mailbox_identity_minter, G_TYPE_OBJECT)

static void
wyrebox_mailbox_identity_minter_finalize (GObject *object)
{
    WyreboxMailboxIdentityMinter *self =
        WYREBOX_MAILBOX_IDENTITY_MINTER (object);

    if (self->generator_destroy != NULL)
        self->generator_destroy (self->generator_data);
    g_clear_object (&self->journal_writer);
    g_clear_pointer (&self->guid_by_key, g_hash_table_unref);
    g_clear_pointer (&self->guids, g_hash_table_unref);
    g_mutex_clear (&self->mint_lock);

    G_OBJECT_CLASS (wyrebox_mailbox_identity_minter_parent_class)->finalize (
        object);
}

static void
wyrebox_mailbox_identity_minter_class_init (
    WyreboxMailboxIdentityMinterClass *klass)
{
    G_OBJECT_CLASS (klass)->finalize = wyrebox_mailbox_identity_minter_finalize;
}

static void
wyrebox_mailbox_identity_minter_init (WyreboxMailboxIdentityMinter *self)
{
    g_mutex_init (&self->mint_lock);
    self->guid_by_key = g_hash_table_new_full (g_str_hash, g_str_equal,
            g_free, identity_entry_free);
    self->guids = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
            NULL);
}

/*
 * The account's length prefix keeps keys distinct whatever bytes the
 * account and namespace ids contain.
 */
static gchar *
registry_key (const gchar *account_id,
    WyreboxMailboxIdentityNamespaceKind namespace_kind,
    const gchar *namespace_id)
{
    return g_strdup_printf ("%d:%" G_GSIZE_FORMAT ":%s%s",
               (int)namespace_kind, strlen (account_id), account_id,
               namespace_id);
}

static void
register_locked (WyreboxMailboxIdentityMinter *self, gchar *key,
    const gchar *guid, guint64 journal_offset, guint64 journal_sequence)
{
    IdentityEntry *entry = g_new0 (IdentityEntry, 1);

    entry->guid = g_strdup (guid);
    entry->journal_offset = journal_offset;
    entry->journal_sequence = journal_sequence;
    g_hash_table_insert (self->guid_by_key, key, entry);
    g_hash_table_add (self->guids, g_strdup (guid));
}

static gboolean
rebuild_registry (WyreboxMailboxIdentityMinter *self,
    const char *journal_root_dir,
    WyreboxMailboxIdentityRecordObserverFunc observer, gpointer observer_data,
    GError **error)
{
    g_autoptr (WyreboxJournalReader) reader = NULL;
    guint64 durable_end =
        wyrebox_journal_writer_get_durable_end (self->journal_writer);

    self->rebuild_end = durable_end;
    reader = wyrebox_journal_reader_new_with_limit (journal_root_dir,
            durable_end, error);
    if (reader == NULL)
        return FALSE;

    for (;;) {
        g_auto (WyreboxJournalRecord) record = { 0 };
        g_auto (WyreboxMailboxIdentityAssignedPayload) payload = { 0 };
        g_autoptr (GError) local_error = NULL;
        g_autofree gchar *key = NULL;
        gboolean eof = FALSE;

        if (!wyrebox_journal_reader_read_next (reader, &record, &eof, error))
            return eof;
        if (observer != NULL)
            observer (&record, observer_data);
        if (record.event_type !=
            WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED)
            continue;

        if (!wyrebox_mailbox_identity_assigned_payload_decode (
                record.payload, &payload, &local_error)) {
            g_set_error (error,
                G_IO_ERROR,
                G_IO_ERROR_INVALID_DATA,
                "failed to decode MailboxIdentityAssigned payload at "
                "sequence %" G_GUINT64_FORMAT ": %s", record.sequence,
                local_error->message);
            return FALSE;
        }

        key = registry_key (payload.account_id, payload.namespace_kind,
                payload.namespace_id);
        if (g_hash_table_contains (self->guid_by_key, key))
            continue;
        if (g_hash_table_contains (self->guids, payload.mailbox_guid)) {
            g_set_error (error,
                G_IO_ERROR,
                G_IO_ERROR_INVALID_DATA,
                "mailbox GUID %s at sequence %" G_GUINT64_FORMAT
                " is already bound to another mailbox", payload.mailbox_guid,
                record.sequence);
            return FALSE;
        }
        register_locked (self, g_steal_pointer (&key), payload.mailbox_guid,
            record.offset, record.sequence);
    }
}

WyreboxMailboxIdentityMinter *
wyrebox_mailbox_identity_minter_new (const char *journal_root_dir,
    WyreboxJournalWriter *journal_writer,
    WyreboxMailboxGuidGeneratorFunc generator, gpointer generator_data,
    GDestroyNotify generator_destroy, GError **error)
{
    return wyrebox_mailbox_identity_minter_new_with_observer (
        journal_root_dir, journal_writer, generator, generator_data,
        generator_destroy, NULL, NULL, error);
}

WyreboxMailboxIdentityMinter *
wyrebox_mailbox_identity_minter_new_with_observer (
    const char *journal_root_dir, WyreboxJournalWriter *journal_writer,
    WyreboxMailboxGuidGeneratorFunc generator, gpointer generator_data,
    GDestroyNotify generator_destroy,
    WyreboxMailboxIdentityRecordObserverFunc observer,
    gpointer observer_data, GError **error)
{
    g_autoptr (WyreboxMailboxIdentityMinter) self = NULL;

    g_return_val_if_fail (journal_root_dir != NULL, NULL);
    g_return_val_if_fail (WYREBOX_IS_JOURNAL_WRITER (journal_writer), NULL);
    g_return_val_if_fail (generator != NULL, NULL);
    g_return_val_if_fail (error == NULL || *error == NULL, NULL);

    self = g_object_new (WYREBOX_TYPE_MAILBOX_IDENTITY_MINTER, NULL);
    self->journal_writer = g_object_ref (journal_writer);
    self->generator = generator;
    self->generator_data = generator_data;
    self->generator_destroy = generator_destroy;

    if (!rebuild_registry (self, journal_root_dir, observer, observer_data,
        error))
        return NULL;

    return g_steal_pointer (&self);
}

guint64
wyrebox_mailbox_identity_minter_get_rebuild_end (
    WyreboxMailboxIdentityMinter *self)
{
    g_return_val_if_fail (WYREBOX_IS_MAILBOX_IDENTITY_MINTER (self), 0);

    return self->rebuild_end;
}

static gboolean
key_is_valid (const gchar *account_id,
    WyreboxMailboxIdentityNamespaceKind namespace_kind,
    const gchar *namespace_id, GError **error)
{
    if (account_id == NULL || account_id[0] == '\0' ||
        !g_utf8_validate (account_id, -1, NULL) ||
        namespace_id == NULL || namespace_id[0] == '\0' ||
        !g_utf8_validate (namespace_id, -1, NULL) ||
        wyrebox_mailbox_identity_namespace_kind_to_string (namespace_kind) ==
        NULL) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_INVALID_ARGUMENT,
            "a mailbox identity needs a UTF-8 account, a known namespace "
            "kind, and a UTF-8 namespace id");
        return FALSE;
    }

    return TRUE;
}

typedef struct
{
    WyreboxMailboxIdentityMinter *self;
    const gchar *key;
    GBytes *payload;
} GuardedAppend;

static gboolean
append_identity_if_absent (const char *journal_root_dir, gpointer user_data,
    GBytes **out_payload, guint64 *out_offset, guint64 *out_sequence,
    GError **error)
{
    GuardedAppend *append = user_data;

    /*
     * The mint lock is held, so the registry cannot change here; this check
     * keeps the record conditional on the key as ADR 0008 specifies. It
     * reads only the registry, never the journal's durable end.
     */
    if (g_hash_table_contains (append->self->guid_by_key, append->key))
        *out_payload = NULL;
    else
        *out_payload = g_bytes_ref (append->payload);

    return TRUE;
}

static void
set_busy_error (GError **error, const gchar *what, const GError *cause)
{
    g_set_error (error,
        G_IO_ERROR,
        G_IO_ERROR_BUSY,
        "mailbox identity %s failed (%s %d): %s", what,
        g_quark_to_string (cause->domain), cause->code, cause->message);
}

/* Takes ownership of @owned_key. */
static gboolean
mint_locked (WyreboxMailboxIdentityMinter *self, const gchar *account_id,
    WyreboxMailboxIdentityNamespaceKind namespace_kind,
    const gchar *namespace_id, gchar *owned_key, gchar **out_guid,
    guint64 *out_journal_offset, guint64 *out_journal_sequence,
    GError **error)
{
    g_autofree gchar *key = owned_key;
    g_autoptr (GError) local_error = NULL;
    g_autoptr (GBytes) payload = NULL;
    g_autofree gchar *guid = NULL;
    GuardedAppend append = { 0 };
    WyreboxMailboxIdentityAssignedPayload identity = { 0 };
    guint64 offset = 0;
    guint64 sequence = 0;

    guid = self->generator (self->generator_data, &local_error);
    if (guid == NULL) {
        if (local_error == NULL) {
            g_set_error (&local_error, G_IO_ERROR, G_IO_ERROR_FAILED,
                "generator returned no GUID and no error");
        }
        set_busy_error (error, "GUID generation", local_error);
        return FALSE;
    }
    if (!wyrebox_mailbox_guid_text_is_valid (guid) ||
        g_hash_table_contains (self->guids, guid)) {
        g_set_error (error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "generated mailbox GUID %s is invalid or already bound", guid);
        return FALSE;
    }

    identity.account_id = (char *)account_id;
    identity.namespace_kind = namespace_kind;
    identity.namespace_id = (char *)namespace_id;
    identity.mailbox_guid = guid;
    payload = wyrebox_mailbox_identity_assigned_payload_encode (&identity,
            &local_error);
    if (payload == NULL) {
        set_busy_error (error, "encoding", local_error);
        return FALSE;
    }

    append.self = self;
    append.key = key;
    append.payload = payload;
    if (!wyrebox_journal_writer_append_guarded (self->journal_writer,
        WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED,
        append_identity_if_absent, &append, &offset, &sequence,
        &local_error)) {
        if (!self->append_failure_logged) {
            g_warning ("mailbox identity append for %s failed: %s",
                account_id, local_error->message);
            self->append_failure_logged = TRUE;
        }
        set_busy_error (error, "append", local_error);
        return FALSE;
    }

    /*
     * The callback cannot skip the record: the key was absent under the mint
     * lock, which is still held.
     */
    g_assert (sequence != 0);
    self->append_failure_logged = FALSE;
    register_locked (self, g_steal_pointer (&key), guid, offset, sequence);
    if (out_guid != NULL)
        *out_guid = g_steal_pointer (&guid);
    if (out_journal_offset != NULL)
        *out_journal_offset = offset;
    if (out_journal_sequence != NULL)
        *out_journal_sequence = sequence;
    return TRUE;
}

gboolean
wyrebox_mailbox_identity_minter_ensure_record (
    WyreboxMailboxIdentityMinter *self, const gchar *account_id,
    WyreboxMailboxIdentityNamespaceKind namespace_kind,
    const gchar *namespace_id, gboolean *out_appended, gchar **out_guid,
    guint64 *out_journal_offset, guint64 *out_journal_sequence,
    GError **error)
{
    g_autofree gchar *key = NULL;
    const IdentityEntry *existing = NULL;
    gboolean ok = FALSE;

    g_return_val_if_fail (WYREBOX_IS_MAILBOX_IDENTITY_MINTER (self), FALSE);
    g_return_val_if_fail (error == NULL || *error == NULL, FALSE);

    if (out_appended != NULL)
        *out_appended = FALSE;
    if (out_guid != NULL)
        *out_guid = NULL;
    if (out_journal_offset != NULL)
        *out_journal_offset = 0;
    if (out_journal_sequence != NULL)
        *out_journal_sequence = 0;
    if (!key_is_valid (account_id, namespace_kind, namespace_id, error))
        return FALSE;

    key = registry_key (account_id, namespace_kind, namespace_id);
    g_mutex_lock (&self->mint_lock);
    existing = g_hash_table_lookup (self->guid_by_key, key);
    if (existing != NULL) {
        if (out_guid != NULL)
            *out_guid = g_strdup (existing->guid);
        if (out_journal_offset != NULL)
            *out_journal_offset = existing->journal_offset;
        if (out_journal_sequence != NULL)
            *out_journal_sequence = existing->journal_sequence;
        g_mutex_unlock (&self->mint_lock);
        return TRUE;
    }

    ok = mint_locked (self, account_id, namespace_kind, namespace_id,
            g_steal_pointer (&key), out_guid, out_journal_offset,
            out_journal_sequence, error);
    g_mutex_unlock (&self->mint_lock);

    if (ok && out_appended != NULL)
        *out_appended = TRUE;
    return ok;
}

gboolean
wyrebox_mailbox_identity_minter_ensure (WyreboxMailboxIdentityMinter *self,
    const gchar *account_id,
    WyreboxMailboxIdentityNamespaceKind namespace_kind,
    const gchar *namespace_id, gboolean *out_appended, gchar **out_guid,
    GError **error)
{
    return wyrebox_mailbox_identity_minter_ensure_record (self, account_id,
               namespace_kind, namespace_id, out_appended, out_guid, NULL,
               NULL, error);
}

gboolean
wyrebox_mailbox_identity_minter_lookup (WyreboxMailboxIdentityMinter *self,
    const gchar *account_id,
    WyreboxMailboxIdentityNamespaceKind namespace_kind,
    const gchar *namespace_id, gchar **out_guid)
{
    g_autofree gchar *key = NULL;
    const IdentityEntry *entry = NULL;

    g_return_val_if_fail (WYREBOX_IS_MAILBOX_IDENTITY_MINTER (self), FALSE);
    g_return_val_if_fail (account_id != NULL, FALSE);
    g_return_val_if_fail (namespace_id != NULL, FALSE);

    if (out_guid != NULL)
        *out_guid = NULL;

    key = registry_key (account_id, namespace_kind, namespace_id);
    g_mutex_lock (&self->mint_lock);
    entry = g_hash_table_lookup (self->guid_by_key, key);
    if (entry != NULL && out_guid != NULL)
        *out_guid = g_strdup (entry->guid);
    g_mutex_unlock (&self->mint_lock);

    return entry != NULL;
}
