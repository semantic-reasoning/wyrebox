# Mutation Journal Contract

## Status

Accepted for the mutation-journal implementation unit of issue 0003. This
contract fixes the minimal append-only journal behavior needed before the first
journal writer, replay worker, or DuckDB materializer is implemented.

## Scope

This contract defines only the canonical mutation journal contract. It covers
writer ownership, journal root policy, append-only record semantics, minimal
record envelope fields, canonical event names, durability, replay, object-store
consistency boundaries, and immutable raw-object rules.

The following details are intentionally out of scope for this contract:

- C implementation.
- DuckDB DDL or schema.
- daemon socket API.
- Cap'n Proto schemas.
- Postfix or Dovecot integration.
- Wirelog rule execution.
- compaction implementation.

## Writer Ownership And Authority

`wyreboxd` is the only writer of the canonical append-only journal. Postfix
helpers, Dovecot backend code, tests that are not journal-unit tests, migration
tools, and administrative utilities must not append canonical journal records
directly.

DuckDB is materialized query and index state fed by journal replay, catch-up,
and later compaction. DuckDB is never the synchronous mutation authority, and a
DuckDB write alone must not make a mutation durable or visible as canonical
WyreBox state.

## Journal Root And Path Policy

The production journal root is durable WyreBox state under
`/var/lib/wyrebox/`. The default journal directory is
`/var/lib/wyrebox/journal`.

The journal component must accept a caller-provided root directory. Tests,
developer tools, and isolated integration runs may use temporary roots instead
of `/var/lib/wyrebox`, but this override changes only storage placement and not
the append-only, durability, writer-ownership, or replay contract.

Concrete segment naming and rotation policy are deferred. Every journal path
used by the first implementation must remain below the configured journal root.

## Append-Only Record Model

The journal is an append-only sequence of records. Once a record is durably
committed at a journal offset, that record's bytes are immutable and must not be
rewritten in place for flags, keywords, mailbox moves, facts, derived views,
materialization, or compaction.

A journal offset is the stable byte offset of a record from the beginning of
the logical journal stream. Offsets are stable external references for logs,
replay checkpoints, and materialization checkpoints. Segment rotation may map a
logical offset to a segment-local location, but it must not renumber committed
records.

The first implementation uses a strictly increasing sequence number in each
record envelope. Replay validates that sequence numbers increase by one in
journal order. The sequence number is a replay integrity aid; the stable
journal offset remains the durable position identifier.

When a committed record is referenced outside the raw journal envelope, this
contract names its replay sequence as `journal_sequence`.

## Record Envelope

Each journal record has a minimal envelope containing:

- `version`: the journal record format version.
- `event_type`: one canonical event name.
- `payload`: event data encoded as payload bytes or a structured payload.
- `sequence`: the strictly increasing record sequence number.
- `checksum`: a checksum over the envelope fields and payload needed to detect
  torn, corrupt, or mismatched records.

The initial checksum algorithm and binary encoding are deferred to the C
implementation unit. The chosen encoding must preserve enough length and
checksum information for replay to detect an invalid trailing record rather
than silently accepting partial bytes as a valid mutation.

## Canonical Event Names

The required canonical event names are:

- `MessageDelivered`
- `MessageAppended`
- `FlagChanged`
- `KeywordChanged`
- `FactInserted`
- `FactRetracted`
- `DerivedViewMembershipChanged`
- `FactsExtracted`
- `MembershipsCopied`
- `MembershipsMoved`
- `MembershipsExpunged`
- `MailboxIdentityAssigned` (specified by ADR 0008; implemented by issue #367
  follow-ups)

`FactsExtracted` records the facts `wyreboxd` extracted from one delivered
message's headers. It carries the account, the message, and the extracted
facts, and it marks the message as extracted even when no fact matched. Replay
applies the first `FactsExtracted` record of a message and ignores later ones.

`MessageAppended` records a Dovecot APPEND into an ordinary mailbox. It carries
the account, destination mailbox, reserved UID and UIDVALIDITY, object key,
size, internal date, header metadata, system flags, and user keywords.
`MembershipsCopied` and `MembershipsMoved` share one payload shape that lists
source and destination mailbox identity, UIDVALIDITY, and per-item source UID,
message id, destination UID, internal date, flags, and keywords. The event
type selects whether source memberships are tombstoned. `MembershipsExpunged`
lists ordinary-mailbox UIDs to tombstone. Operation behavior for these events
is defined in `docs/contracts/core-daemon-api.md` and
`docs/contracts/mailbox-storage-model.md`.

`MailboxIdentityAssigned` records the GUID `wyreboxd` minted for one ordinary
mailbox or derived view. It carries the account, the namespace kind
(`mailbox` or `derived_view`), the `mailbox_id` or `view_id`, and the
lowercase UUIDv7 `mailbox_guid`; it carries no mailbox name. Replay applies
the first record for a key and ignores later ones; a GUID already bound to
another key is corruption. Specified by ADR 0008; implemented by issue #367
follow-ups.

Additional event names require an update to this contract or a follow-up
contract before implementation.

## Durability Semantics

Delivery success requires both durable raw object storage and durable journal
append of the corresponding `MessageDelivered` event. `wyreboxd` must not return
delivery success before the raw object bytes are durable and the journal record
has reached the configured durable commit boundary.

For delivery events, group commit is allowed only when the daemon waits for the
group's durable journal commit before returning success for any delivery in
that group. A delivery request whose journal record has not reached the durable
commit boundary must be reported as temporary failure or remain incomplete, not
as success.

Flag and keyword mutations are canonical only after the corresponding
`FlagChanged` record is durably appended. One flag/keyword update writes
exactly one `FlagChanged` record carrying the update mode, the system flags,
and the user keywords together, so a change to both is never split across
records. That record may cover one UID or a homogeneous ascending list of
accepted UIDs that share the same mode, system flags, and user keywords.
`KeywordChanged` is reserved: it is not written and replay does not
materialize it. Group commit is allowed for flag and keyword mutations if the
caller does not receive durable success until the grouped records are durable.
Deferred acknowledgement of flag or keyword success is allowed; acknowledging
success before durable journal append is not allowed.

`MessageAppended` has the same durability guarantee as delivery: the
content-addressed raw object must be durable before the journal record is
durable, and caller-observed success requires both. `MembershipsCopied`,
`MembershipsMoved`, and `MembershipsExpunged` are canonical only after their
journal records are durably appended; they do not write object-store bytes.

`MailboxIdentityAssigned` is a separate durable append that precedes the first
delivery, APPEND, or derived-view membership record relying on a mailbox first
used after the upgrade; identities adopted at startup follow the earlier records
of pre-upgrade mailboxes. A failed identity append makes the dependent request a
temporary failure, and no dependent success is acknowledged before the identity
record is durable. Specified by ADR 0008; implemented by issue #367 follow-ups.

## Replay Behavior

Replay processes valid records in journal order from the beginning of the
logical journal stream or from a validated checkpoint. Replay applies only
records whose envelope, sequence, length, event type, and checksum are valid.

A torn or invalid trailing record must be detected explicitly. Replay may stop
at the last valid committed record and quarantine, truncate, or report the
invalid trailing bytes according to the later implementation policy, but it
must not apply the torn or invalid trailing record as a mutation.

Journal replay must be able to restore in-memory hot state and feed DuckDB
materialization after restart. DuckDB catch-up and rebuild consume the journal
as input; DuckDB contents do not replace the journal as the source of canonical
mutation truth.

Delivery catch-up holds an account whose INBOX cannot be materialized and keeps
materializing other accounts. Replay then resumes from the checkpoint before
the earliest held record and re-applies later deliveries idempotently
(`docs/adr/0003-delivery-materialization-isolation.md`).

`MailboxIdentityAssigned` records are applied in journal order before the
held-account check, so a held account still receives its identities, and
re-applying them is idempotent (`docs/adr/0008-daemon-minted-mailbox-guid.md`).
Specified by ADR 0008; implemented by issue #367 follow-ups.

A daemon that meets an event type it does not know stops the safe scan with
`unknown-event-type` and refuses to start. It must not truncate that record:
the journal was written by a newer `wyreboxd`, and downgrading after a newer
event type was appended is not supported. Such a daemon logs a journal
segment that does not have a recoverable torn suffix.

## Object Store Consistency Boundary

The raw object for a `MessageDelivered` event must exist durably in the object
store before the `MessageDelivered` journal record is durably committed. The
same rule applies to `MessageAppended`: its raw object must be durable before
the `MessageAppended` journal record is committed.

An orphaned durable object without a committed `MessageDelivered` event is
recoverable garbage, not delivered mail. Recovery may keep it for later
deduplication or remove it during cleanup, but mailbox-visible delivery is
derived from the committed journal event, not from object presence alone. An
orphaned object left by a failed APPEND is likewise recoverable garbage, not
mailbox-visible mail.

If a `MessageDelivered` or `MessageAppended` record references a missing raw
object during replay, replay must treat the condition as journal/object-store
inconsistency requiring repair or operator-visible failure. It must not
synthesize delivered or appended mail from missing raw bytes.

## Delivery Occurrence Identity Boundary

For replay and materialization, `journal_offset` plus `journal_sequence`
identifies a committed delivery/projection occurrence. That occurrence identity
belongs to the journal and its projected state, not to the immutable raw object.

`object_key` identifies immutable raw RFC 5322 bytes only. It is not a delivered
message occurrence identity. The same `object_key` may back multiple committed
`MessageDelivered` records and therefore multiple deliveries or projections.

This boundary does not define duplicate suppression, retry idempotency, same RFC
Message-ID policy, or broader duplicate policy. Those policies require later
contracts before implementation.

## Raw Object Immutability

Raw RFC 5322 object bytes are never rewritten for journaled mutations. Flags,
keywords, mailbox moves, facts, virtual mailbox membership, derived view
membership, DuckDB materialization, Wirelog-derived state, and compaction must
record their changes outside the raw object byte stream.

The mutation journal records state changes that refer to immutable raw objects;
it does not mutate the raw objects themselves.
