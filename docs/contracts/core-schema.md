# Core Schema Contract

## Status

Accepted for issue 0003. This contract defines the first DuckDB materialized
schema design at the contract level before SQL implementation details are
committed.

## Scope

This contract defines DuckDB materialized-schema shape and ownership rules only.
It does not define the implementation language, SQL runtime internals, or the
full query-safety policy engine.

The following details are intentionally out of scope:

- DuckDB C++ engine integration details.
- Wirelog query language implementation.
- Postfix or Dovecot transport wiring.
- Cap'n Proto socket schema.
- Daemon restart orchestration beyond materialization expectations.

## Canonical State And Materialized DuckDB Boundary

The append-only mutation journal is the canonical WyreBox write source.
`wyreboxd` is the only component that appends canonical mutations.

DuckDB stores materialized query and index state derived from canonical sources.
DuckDB is not the canonical mutation authority.

Raw RFC 5322 objects remain immutable in the object store and are never the
mutation source for flags, mailbox moves, facts, or virtual views.

## Stable Identity And Reference Model

Stable identifiers at contract level are:

- `account_id`: account owner boundary for mailbox hierarchy and authorization
  scope.
- `message_id`: message entity identity owned by WyreBox.
- `object_id`: immutable object identity from content.
- `mailbox_id`: mailbox identity for each ordinary mailbox.
- `view_id`: virtual mailbox view identity.
- `membership_id`: one mailbox view membership instance.
- `mailbox_guid`: the UUIDv7 GUID `wyreboxd` minted for one ordinary mailbox or
  virtual view; it is never reused
  (`docs/adr/0008-daemon-minted-mailbox-guid.md`). Specified by ADR 0008;
  implemented by issue #367 follow-ups.

Messages reference immutable objects by immutable `object_id`.
`object_id` is the immutable content-based object key produced by the object-store
contract.

Object references in schema records must never imply raw byte rewrites. A raw
object may be shared by many memberships without changing the object bytes.

An object key identifies immutable raw RFC 5322 bytes only. It does not identify
a delivered-message occurrence. The same object key may back multiple committed
MessageDelivered records, and materialized message or membership rows must not
treat object identity as delivery occurrence identity.

For replay and materialized projections, journal location is the delivery
occurrence boundary: `journal_offset` plus `journal_sequence` identifies a
committed delivery/projection occurrence. This contract does not define
duplicate suppression, retry idempotency, same RFC Message-ID policy, or broader
duplicate policy.

## Required Materialized Schema Objects

A first-phase materialized schema must provide, at minimum, these logical tables
and views:

- `accounts`: account catalog keyed by `account_id`; this is the owner boundary
  for ordinary mailboxes, virtual views, messages, object references, and
  membership visibility.
- `objects`: immutable object metadata keyed by `object_id`.
- `messages`: message records keyed by `message_id`, referencing
  `objects.object_id`.
- `mailboxes`: ordinary mailbox catalog keyed by `mailbox_id`, referencing
  `accounts.account_id`, and carrying the stable IMAP-visible hierarchy name
  plus identity and visibility state for LIST and SELECT behavior.
- `derived_views`: virtual mailbox view catalog keyed by `view_id`, referencing
  `accounts.account_id`, carrying the IMAP-visible view name, definition or rule
  reference, and identity and visibility state for virtual LIST and SELECT
  behavior.
- `mailbox_memberships`: message-to-ordinary-mailbox links referencing
  `messages.message_id` and `mailboxes.mailbox_id`, carrying mailbox-scoped
  state such as UID, internal date, fetch visibility (`is_visible`),
  `journal_item` for multi-item COPY/MOVE records, and optional tombstone
  fields (`expunged_journal_offset`, `expunged_journal_sequence`) set when
  `MembershipsExpunged` or `MembershipsMoved` hides the membership.
- `mailbox_uid_state`: per-mailbox and per-view UID namespace state, including
  `uidnext` and `uidvalidity`, referencing either `mailboxes.mailbox_id` or
  `derived_views.view_id`.
- `mailbox_identities`: one row per minted mailbox GUID, keyed like
  `mailbox_uid_state` by account, namespace kind, and either
  `mailboxes.mailbox_id` or `derived_views.view_id`, with a unique
  `mailbox_guid` and the `MailboxIdentityAssigned` journal position. A row
  exists only after an identity was minted. Specified by ADR 0008; implemented
  by issue #367 follow-ups.
- `message_flags`: mailbox-scoped flags materialized from canonical mutation
  records.
- `message_keywords`: mailbox-scoped keywords materialized from canonical
  mutation records.
- `message_facts`: fact rows materialized from fact mutation records and derived
  sources.
- `message_fact_extractions`: one row per message whose delivery-time facts
  were extracted, with the fact count and the `FactsExtracted` journal
  position.
- `derived_view_refresh_state`: per account, the journal sequence the last
  derived view refresh covered and a hash of the rules and views it used.
  It is rebuildable: without a row, the next refresh evaluates every message
  of the account.
- `derived_view_memberships`: Wirelog-derived membership rows for virtual mailbox
  views, referencing `derived_views.view_id` and `messages.message_id`.
- `schema_metadata`: schema contract metadata including schema version.
- `materialization_checkpoint`: progress and replay position of canonical replay,
  including last journal byte offset and sequence.

`mailboxes` and `derived_views` are the required identity catalogs for ordinary
and virtual exposures. `mailbox_memberships` and `derived_view_memberships` are
membership rows that reference those catalogs.

## Mailbox And Virtual Mailbox UID Contract

Each ordinary mailbox and each virtual mailbox has its own UID namespace.
Each namespace owns its own `UIDNEXT` and `UIDVALIDITY` state in
`mailbox_uid_state`.

Ordinary and virtual names are account-scoped IMAP-visible names stored through
the `mailboxes` and `derived_views` catalogs. Membership and UID rows must refer
to those catalogs rather than inventing mailbox identity from membership rows.

Virtual mailboxes are first-class WyreBox views and expose memberships through
`derived_view_memberships`.
They are backed by Wirelog-derived source membership facts and are not built by
duplicating raw message objects.

## Flags And Keywords As Materialized State

Flags and keywords are not stored in raw RFC 5322 objects.
They are represented as separate rows in materialized state tables and must be
derived from `FlagChanged` journal records, each of which carries both the
system flag and user keyword change of one update. `KeywordChanged` is reserved
and never materialized.

Mailbox mutations can only change materialized flag/keyword rows and membership
rows as required by schema contracts.

## Facts As Materialized State

`message_facts` rows are derived from `FactInserted` and `FactRetracted`
journal records, replayed in journal order with deliveries and flag changes
under the same materialization checkpoint and per-account holds. A fact
belongs to the account named by its scope. Its identity is its source,
predicate, and arguments, and the first argument names the WyreBox message.
A retraction keeps the row and records the retracting journal sequence in
`retracted_at_unix_us`; a later insert of the same fact reactivates it.
Replaying the journal into an empty catalog reproduces the same rows.

Facts extracted at delivery come from `FactsExtracted` records. Replay inserts
the facts and one `message_fact_extractions` row for the message; facts that
already exist are kept. `DerivedViewMembershipChanged` records restore
`derived_view_memberships` rows and the view's `mailbox_uid_state`, so a
rebuilt catalog keeps the same virtual UIDs and UIDVALIDITY.

## Schema Versioning And Migration Policy

`schema_metadata` stores an explicit `schema_version` value.

Schema changes must be applied through explicit migration steps that are
documented in adjacent planning artifacts and then reflected in `schema_version`.

A restart may run with a supported schema version, must reject unknown versions,
and must require an explicit migration for unknown schema jumps.

## Restart And Replay Regeneration Expectations

Materialized tables are rebuildable.
`wyreboxd` restart replay may rebuild all materialized state from canonical
journal plus object-store inputs and Wirelog fact/rule-derived sources where
applicable.

Replay must converge on equivalent `objects`, `messages`, `mailbox_memberships`,
`accounts`, `mailboxes`, `derived_views`, `message_flags`, `message_keywords`,
`mailbox_uid_state`, `mailbox_identities` (once ADR 0008 is implemented),
`message_facts`, `message_fact_extractions`,
`derived_view_memberships`, and
`schema_metadata` content for the same accepted journal prefix.

`materialization_checkpoint` must track durable replay position and allow restart
to continue from the last fully materialized position.

The delivery materialization checkpoint never leads an unapplied record, but it
may lag behind records that are already materialized: when an account's INBOX
cannot be materialized, the checkpoint stops before that account's earliest
held record while other accounts keep materializing
(`docs/adr/0003-delivery-materialization-isolation.md`). Re-applying an already
materialized delivery is therefore required to be idempotent.
Delivery-created `mailbox_memberships` rows must not be hard-deleted: EXPUNGE
and MOVE hide them with a tombstone (`is_visible` becomes false and the
expunge journal position is recorded) so a later catch-up pass can still match
the delivery row exactly when the tombstone's `expunged_journal_sequence` is
later than the delivery. Re-applying COPY, MOVE, or APPEND when the
destination membership id already exists must accept the existing row when its
UID, message, `journal_item`, and journal position match. Re-applying
`MembershipsExpunged` against a row already tombstoned by that same record is
a no-op.

## Query And API Safety Boundary

DuckDB query usage is read/materialized-query oriented in this contract phase.

Non-admin clients must not be able to execute arbitrary write SQL against the
materialized store.

Administrative write operations are explicit operations, not arbitrary SQL text.
Materialized state updates are driven by replay and migration steps under
`wyreboxd` control.
