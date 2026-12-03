journal_writer_test = executable(
  'test-journal-writer',
  'test-journal-writer.c',
  dependencies: [wyrebox_dep],
  link_args: ['-Wl,--wrap=wyrebox_journal_reader_scan_safe_prefix_for_segment_fd'],
)

journal_reader_test = executable(
  'test-journal-reader',
  'test-journal-reader.c',
  dependencies: [wyrebox_dep],
)

message_delivered_payload_test = executable(
  'test-message-delivered-payload',
  'test-message-delivered-payload.c',
  dependencies: [wyrebox_dep],
)

derived_view_membership_changed_payload_test = executable(
  'test-derived-view-membership-changed-payload',
  'test-derived-view-membership-changed-payload.c',
  dependencies: [wyrebox_dep],
)

facts_extracted_payload_test = executable(
  'test-facts-extracted-payload',
  'test-facts-extracted-payload.c',
  dependencies: [wyrebox_dep],
)

flag_changed_payload_test = executable(
  'test-flag-changed-payload',
  'test-flag-changed-payload.c',
  dependencies: [wyrebox_dep],
)

memberships_expunged_payload_test = executable(
  'test-memberships-expunged-payload',
  'test-memberships-expunged-payload.c',
  dependencies: [wyrebox_dep],
)

memberships_copied_payload_test = executable(
  'test-memberships-copied-payload',
  'test-memberships-copied-payload.c',
  dependencies: [wyrebox_dep],
)

message_appended_payload_test = executable(
  'test-message-appended-payload',
  'test-message-appended-payload.c',
  dependencies: [wyrebox_dep],
)

mailbox_identity_assigned_payload_test = executable(
  'test-mailbox-identity-assigned-payload',
  'test-mailbox-identity-assigned-payload.c',
  dependencies: [wyrebox_dep],
)

daemon_audit_payload_test = executable(
  'test-daemon-audit-payload',
  'test-daemon-audit-payload.c',
  dependencies: [wyrebox_dep],
)

journal_event_test = executable(
  'test-journal-event',
  'test-journal-event.c',
  dependencies: [wyrebox_dep],
)

message_delivered_journal_test = executable(
  'test-message-delivered-journal',
  'test-message-delivered-journal.c',
  dependencies: [wyrebox_dep],
)

fact_mutation_journal_test = executable(
  'test-fact-mutation-journal',
  'test-fact-mutation-journal.c',
  dependencies: [wyrebox_dep],
)

test('local journal writer', journal_writer_test)
test('local journal reader', journal_reader_test)
test('message delivered payload codec', message_delivered_payload_test)
test('derived view membership changed payload',
  derived_view_membership_changed_payload_test)
test('facts extracted payload', facts_extracted_payload_test)
test('flag changed payload', flag_changed_payload_test)
test('memberships expunged payload', memberships_expunged_payload_test)
test('memberships copied payload', memberships_copied_payload_test)
test('message appended payload', message_appended_payload_test)
test('mailbox identity assigned payload',
  mailbox_identity_assigned_payload_test)
test('daemon audit payload', daemon_audit_payload_test)
test('journal event', journal_event_test)
test('message delivered journal', message_delivered_journal_test)
test('fact mutation journal', fact_mutation_journal_test)
