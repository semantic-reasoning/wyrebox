#include "wyrebox-journal-event.h"

#include <gio/gio.h>

static void
test_event_type_catalog_is_enumerable (void)
{
    g_assert_cmpuint (wyrebox_journal_event_type_catalog_size (), ==, 13);
    g_assert_cmpuint (wyrebox_journal_event_type_catalog_size (), ==,
        WYREBOX_JOURNAL_EVENT_LAST + 1);
    g_assert_nonnull (wyrebox_journal_event_type_catalog_at (0));
    g_assert_nonnull (wyrebox_journal_event_type_catalog_at (12));
    g_assert_null (wyrebox_journal_event_type_catalog_at (13));
}

static void
test_event_type_catalog_is_ordered_by_event_type (void)
{
    for (gsize index = 0; index < wyrebox_journal_event_type_catalog_size ();
        index++) {
        const WyreboxJournalEventTypeDescriptor *descriptor =
            wyrebox_journal_event_type_catalog_at (index);

        g_assert_nonnull (descriptor);
        g_assert_cmpuint (descriptor->event_type, ==, index);
        g_assert_cmpstr (descriptor->event_type_name, ==,
            wyrebox_journal_event_type_to_string (descriptor->event_type));
    }
}

static void
test_event_type_catalog_resolves_known_event_types (void)
{
    const WyreboxJournalEventTypeDescriptor *descriptor = NULL;

    descriptor = wyrebox_journal_event_type_catalog_lookup
            (WYREBOX_JOURNAL_EVENT_MESSAGE_DELIVERED);
    g_assert_nonnull (descriptor);
    g_assert_cmpstr (descriptor->event_type_name, ==, "MessageDelivered");
    g_assert_cmpstr (descriptor->payload_schema_version, ==,
        "journal.payload.message-delivered.v1");

    descriptor = wyrebox_journal_event_type_catalog_lookup
            (WYREBOX_JOURNAL_EVENT_DAEMON_AUDIT_RECORDED);
    g_assert_nonnull (descriptor);
    g_assert_cmpstr (descriptor->event_type_name, ==, "DaemonAuditRecorded");

    descriptor = wyrebox_journal_event_type_catalog_lookup
            (WYREBOX_JOURNAL_EVENT_FACTS_EXTRACTED);
    g_assert_nonnull (descriptor);
    g_assert_cmpstr (descriptor->event_type_name, ==, "FactsExtracted");
    g_assert_cmpstr (descriptor->payload_schema_version, ==,
        "journal.payload.facts-extracted.v1");

    descriptor = wyrebox_journal_event_type_catalog_lookup
            (WYREBOX_JOURNAL_EVENT_MEMBERSHIPS_EXPUNGED);
    g_assert_nonnull (descriptor);
    g_assert_cmpstr (descriptor->event_type_name, ==, "MembershipsExpunged");
    g_assert_cmpstr (descriptor->payload_schema_version, ==,
        "journal.payload.memberships-expunged.v1");

    descriptor = wyrebox_journal_event_type_catalog_lookup
            (WYREBOX_JOURNAL_EVENT_MEMBERSHIPS_COPIED);
    g_assert_nonnull (descriptor);
    g_assert_cmpstr (descriptor->event_type_name, ==, "MembershipsCopied");
    g_assert_cmpstr (descriptor->payload_schema_version, ==,
        "journal.payload.memberships-copied.v1");

    descriptor = wyrebox_journal_event_type_catalog_lookup
            (WYREBOX_JOURNAL_EVENT_MEMBERSHIPS_MOVED);
    g_assert_nonnull (descriptor);
    g_assert_cmpstr (descriptor->event_type_name, ==, "MembershipsMoved");
    g_assert_cmpstr (descriptor->payload_schema_version, ==,
        "journal.payload.memberships-copied.v1");

    descriptor = wyrebox_journal_event_type_catalog_lookup
            (WYREBOX_JOURNAL_EVENT_MESSAGE_APPENDED);
    g_assert_nonnull (descriptor);
    g_assert_cmpstr (descriptor->event_type_name, ==, "MessageAppended");
    g_assert_cmpstr (descriptor->payload_schema_version, ==,
        "journal.payload.message-appended.v1");

    descriptor = wyrebox_journal_event_type_catalog_lookup
            (WYREBOX_JOURNAL_EVENT_MAILBOX_IDENTITY_ASSIGNED);
    g_assert_nonnull (descriptor);
    g_assert_cmpstr (descriptor->event_type_name, ==,
        "MailboxIdentityAssigned");
    g_assert_cmpstr (descriptor->payload_schema_version, ==,
        "journal.payload.mailbox-identity-assigned.v1");
}

static void
test_event_type_catalog_preserves_string_names (void)
{
    const WyreboxJournalEventTypeDescriptor *descriptor = NULL;

    descriptor = wyrebox_journal_event_type_catalog_at (2);
    g_assert_nonnull (descriptor);
    g_assert_cmpstr (descriptor->event_type_name, ==, "KeywordChanged");
    g_assert_cmpstr (descriptor->description, ==, "Keyword mutation event");
}

int
main (int argc, char **argv)
{
    g_test_init (&argc, &argv, NULL);

    g_test_add_func ("/journal/event-type-catalog/is-enumerable",
        test_event_type_catalog_is_enumerable);
    g_test_add_func ("/journal/event-type-catalog/is-ordered-by-event-type",
        test_event_type_catalog_is_ordered_by_event_type);
    g_test_add_func ("/journal/event-type-catalog/resolves-known-event-types",
        test_event_type_catalog_resolves_known_event_types);
    g_test_add_func ("/journal/event-type-catalog/preserves-string-names",
        test_event_type_catalog_preserves_string_names);

    return g_test_run ();
}
