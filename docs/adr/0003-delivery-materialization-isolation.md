# ADR 0003: Delivery Materialization Isolation And Retry

## Status

Accepted for issue #317. Amended by issue #331 (object, catalog, and storage
recovery error classification). Amended by issue #337 (paired storage
markers). Amended by issue #367 (daemon-minted mailbox GUIDs, ADR 0008).
`.internal-docs/` is not part of the repository, so this ADR
together with the referenced contract sections is the decision record.

## Context

`wyreboxd` acknowledges a delivery after the raw object and the
`MessageDelivered` journal record are durable, then materializes journaled
deliveries into each account's INBOX in DuckDB. Catch-up resumes from one
global `materialization_checkpoint`, groups consecutive records into
per-account runs, and applies each run in one DuckDB transaction that also
advances the checkpoint.

Before this decision the first run that could not be applied stopped the whole
pass. A deterministic problem in one account, such as an INBOX row that is not
selectable or a `mailbox_uid_state` row with an unexpected UIDVALIDITY, blocked
every account behind it:

- deliveries were still acknowledged, but no account saw new mail;
- the main-loop retry warned every 5 s with no backoff or limit;
- the next restart exited with `EX_DATAERR`, so all later deliveries
  temporarily failed.

Transient causes, such as a locked DuckDB file or an I/O error, also exited
with `EX_DATAERR`, which is wrong for a supervisor restart policy.

## Decision

### Per-account hold, kept in memory

A catch-up pass holds an account instead of stopping:

- A run that fails with `G_IO_ERROR_INVALID_DATA` holds its account for the
  rest of the pass. The run's transaction is rolled back, and every later run
  of that account in the pass is skipped, so a held account never receives
  records out of journal order.
- Before a run is applied, the raw object of each of its records is read and
  checked against the journaled size and SHA-256 key. A missing, truncated,
  or tampered object holds the account at the run's first record with
  `G_IO_ERROR_INVALID_DATA`. Any other object read error, such as a
  permission or I/O error, also holds the account, keeping the object store's
  error, so a transient object problem in one account never stops the others
  and clears on a later pass. Raw objects are deduplicated by content, so one
  bad object holds every account that references it.
- DuckDB constraint violations raised while writing a run's account-owned rows
  are reported as `G_IO_ERROR_INVALID_DATA`, because they are deterministic for
  that account. Checkpoint writes are not classified this way.
- Any other error while applying a run (DuckDB I/O, lock, or connection
  failure) aborts the whole pass. These failures are global and would affect
  every later account too.
- Failures before any run is applied still abort the pass: metadata load,
  unsafe journal suffix, checkpoint seek, journal record replay, a record
  without an account identity, and an object store root
  (`objects/sha256`) that is missing or not accessible, as when the object
  store is not mounted. A missing root therefore stops every account and
  retries, instead of holding every account.
- At startup `wyreboxd` never creates the object store root. A missing root
  exits with `EX_TEMPFAIL` (75) and creates nothing, whether or not the
  journal has records, so starting before the object store is mounted neither
  writes into the mount point nor reports every delivery as missing.
  Likewise, a delivery while the root is missing fails with
  `G_IO_ERROR_BUSY`, a temporary failure that Postfix retries, and creates
  nothing.

Holds are not persisted. Every pass re-derives them from the journal and the
catalog, so a fixed INBOX recovers automatically on the next pass, and a
restart rediscovers a hold that still exists.

### Paired storage markers

- The journal root holds `wyrebox-journal.marker` and the object store root
  holds `wyrebox-object-store.marker`. Both record the same storage ID, so a
  root that is not mounted, or a volume from another installation, is
  detected before anything is written.
- At startup `wyreboxd` checks the markers right after loading its
  configuration and creates nothing until both storage markers exist and
  match. It does not open the object store, recover a torn journal suffix,
  create the journal, or prepare the catalog before that check.
  - Both markers missing (`storage is not initialized`) or one marker missing
    (`storage marker <path> does not exist but <path> does`) exits with
    `EX_TEMPFAIL` (75), as does a marker that cannot be read.
  - A marker that is malformed, larger than 4 KiB, has an unsupported format
    or role, or holds an invalid storage ID, and two markers with different
    storage IDs (`storage markers do not match`), exit with `EX_DATAERR`
    (65). Mounting a volume from another installation is an operator error
    that restarting cannot fix.
- Only `wyreboxd --initialize-storage` writes storage markers. It runs once on
  a new installation and once when upgrading existing storage, then exits:
  - It writes the missing markers only when both roots hold data or neither
    does. The journal holds data when its segment file is not empty, and the
    object store when `objects/sha256` has any entry. Otherwise it refuses
    with 75 and writes nothing, because one empty side means that volume is
    probably not mounted.
  - It creates the journal root and `objects/sha256`, then writes the journal
    marker first and the object store marker second. Running it again
    completes a lone journal marker left by an interrupted run, and it
    refuses a lone object store marker, which an interrupted run never
    leaves.
  - Invalid or mismatched markers are refused with 65 and left unchanged.
- The storage ID is a UUIDv7 generated with libchronoid
  (`docs/contracts/libchronoid-dependency.md`). Only `wyreboxd` links
  libchronoid.

### Checkpoint invariant

The checkpoint advances only inside a run's transaction, and only while the
pass reads from the persisted checkpoint and has no held account, including
holds carried into a post-ingest pass. After the first hold, later
healthy runs commit their memberships without moving the checkpoint. The
checkpoint therefore stops just before the earliest held record, never leads
an unapplied record, and never moves backwards.

Healthy accounts' records after a hold are re-read on later passes. Applying
an already materialized record is idempotent: the object, message, header, and
membership rows must match exactly, and an existing membership consumes no
UID. Delivery-created `mailbox_memberships` rows are never hard-deleted.
`MembershipsExpunged` and `MembershipsMoved` hide them with a tombstone
(`is_visible` false plus `expunged_journal_offset` /
`expunged_journal_sequence`) so a delivery re-apply can still match the row
exactly when the tombstone's journal sequence is later than the delivery.
`MessageAppended`, `MembershipsCopied`, and `MembershipsMoved` destination
rows follow the same accept-existing-row rule when their membership id,
UID, message, item index, and journal position match.

### UID determinism

UIDs are assigned per mailbox in that mailbox's journal order. A healthy
account's UIDs do not depend on other accounts. A held account receives
nothing at or after its earliest held record and, once recovered, receives its
records in journal order. Restart and catalog rebuild therefore converge on the
same UIDs. Without holds, materialization output is unchanged.

### Scan cursor

Re-reading the journal from the checkpoint on every delivery while an account
stays held costs work proportional to the backlog. The daemon keeps an
in-memory scan cursor at the last record it processed:

- Post-ingest passes continue from the cursor, skip runs of already held
  accounts, and may hold more accounts. They advance the checkpoint only while
  no account is held and the cursor equals the checkpoint.
- The retry timer runs a full pass from the persisted checkpoint with an empty
  hold set, which replaces the hold set and moves the cursor to the end of
  that pass, or clears it when the pass is clean.
- A pass that aborts resets the cursor to the persisted checkpoint and keeps
  the previous hold set.
- The cursor and hold set are lost on restart; the startup pass is a full pass.

The journal safe-prefix scan still reads the whole journal on every pass, and
a full pass still revalidates raw objects from the checkpoint onwards, so a
long-lived hold makes retries and startup slower. Holds should be fixed
promptly.

### Retry backoff and logging

- A retry is scheduled when a pass aborts or ends with at least one held
  account. The first interval is 5 s, each retry doubles it, and it is capped
  at 5 minutes. A clean pass, with no abort, no held account, and reading from
  the persisted checkpoint, resets the interval and cancels any pending retry.
  Other post-ingest passes never reschedule or reset a pending retry, so steady
  delivery traffic cannot postpone it.
- Each retry uses a one-shot timer; the next one is scheduled only if the
  retry fails again.
- Warnings carry the account, journal offset, journal sequence, and error.
  A warning is logged when the failure state changes (a new held account, a
  cleared hold, or a different error) and otherwise at most once per cap
  interval as a summary. Repeated identical failures are logged at debug
  level. Recovery is logged as a message.
- The daemon exposes the materialization state (OK, retrying, or held), the
  consecutive failure count, the next retry interval, the held accounts, and
  the last error through a GObject status getter. An operator-facing status
  operation is follow-up work (#330); until then the warnings are the
  operator interface.

### Startup policy and exit codes

- A held account at startup is not fatal. `wyreboxd` logs the hold, starts
  serving, and schedules the retry. This replaces the #307 decision that any
  startup catch-up failure is fatal, for account-level problems only.
- A startup catch-up abort or a catalog preparation failure is fatal:
  - `G_IO_ERROR_INVALID_DATA` and `G_IO_ERROR_NOT_SUPPORTED` exit with
    `EX_DATAERR` (65). These are permanent: corrupt or account-less journal
    data, an unsafe journal suffix, a catalog schema newer than supported, a
    catalog migration that needs an offline checkpoint, or a catalog file
    that is not a valid or compatible DuckDB database.
  - Every other error exits with `EX_TEMPFAIL` (75), for example a locked
    DuckDB file or an I/O error.
- `wyreboxd` never runs checkpoint-requiring catalog migration steps itself,
  so a catalog migration step whose checkpoint precondition is not met fails
  with `G_IO_ERROR_NOT_SUPPORTED` and exits with 65. Callers that assert the
  precondition without materialization checkpoint metadata get
  `G_IO_ERROR_INVALID_DATA`. No shipped command runs these steps; rebuilding
  the catalog from the journal is the supported recovery.
- DuckDB reports open failures only as message text, so `wyreboxd`
  classifies the message: a lock held by another process is
  `G_IO_ERROR_BUSY` (75), a file that is not a valid or intact DuckDB database
  is `G_IO_ERROR_INVALID_DATA` (65), an unsupported DuckDB storage version is
  `G_IO_ERROR_NOT_SUPPORTED` (65), and any other message stays
  `G_IO_ERROR_FAILED` (75).
- Delivery storage recovery and validation, which runs before catalog
  preparation, does not stop startup for a journaled delivery whose raw
  object is missing or does not match the journaled size or SHA-256 key.
  `wyreboxd` logs a warning with the number of such deliveries and the first
  journal sequence, starts, and delivery catch-up holds the accounts that
  reference them. A raw object that exists but cannot be read, for example
  because of a permission or I/O error, exits with `EX_TEMPFAIL` (75) at
  startup, while at runtime it holds the account; a restart retries the whole
  check. Corrupt journal data still exits with `EX_DATAERR` (65).
- The shipped `wyreboxd.service` sets `RestartPreventExitStatus=65`, so
  systemd keeps restarting after transient failures but not after permanent
  ones.

### No new identifier

Holds are keyed by account identity and reported with journal offset and
sequence, which already identify a delivery. No new identifier is introduced
for holds, so no UUIDv7 dependency is added for them. The storage ID above and
the mailbox GUIDs of `docs/adr/0008-daemon-minted-mailbox-guid.md`, once
implemented by issue #367 follow-ups, are the only UUIDv7 values that
`wyreboxd` generates.

## Alternatives Considered

A persisted per-account hold or per-account checkpoint table was rejected:

- it needs a schema version bump and migration, and changes recovery
  validation, admin checkpoint reporting, and the backup-restore contract;
- replay still has to start at the minimum position across accounts, so it
  saves no journal reading;
- it is materialized state about materialized state: a rebuilt or restored
  catalog would drop or carry stale holds.

## Consequences And Known Gaps

- An object store that is mounted but fails reads for every object, for
  example on a failing disk, fails every object check, so catch-up holds every
  account with pending deliveries instead of stopping.
- Only deliveries after the materialization checkpoint are held. A delivery
  that was already materialized and later lost its raw object is reported only
  by the startup warning, and fetching that message fails.
- A raw object that is permanently lost keeps every account that references
  it held until the object is restored. There is no supported way to skip the
  delivery, and later deliveries for those accounts are not materialized
  (#338).
- An object that exists but cannot be read stops startup with `EX_TEMPFAIL`,
  so systemd restarts `wyreboxd` until its start rate limit stops it, while
  the same object at runtime only holds its accounts (#339).
- Running `--initialize-storage` while a volume is not mounted, when both
  roots look empty, initializes the mount point. Markers detect the volume
  that is missing later, but the shipped unit's `RequiresMountsFor=` and the
  operator's check of the mounts are the only guard during initialization.
- Two concurrent `--initialize-storage` runs can leave markers with different
  storage IDs. Startup then exits with 65 until an operator removes the
  markers and initializes again.
- Any entry under `objects/sha256` counts as object data, including an empty
  shard directory or a temporary file left by a failed delivery, so
  `--initialize-storage` refuses storage whose journal is empty but whose
  object store holds only such leftovers.
- DuckDB open failures are classified by the text of DuckDB's error message
  in the pinned DuckDB release. An unrecognised message, for example a failed
  WAL replay, exits with `EX_TEMPFAIL` and systemd keeps restarting until its
  start rate limit stops it. The catalog services opened after catalog
  preparation still exit with `EX_OSERR`.
- `wyrebox-admin materialization-checkpoint` reports the latest
  materialization manifest, not the delivery `materialization_checkpoint`
  row, and cannot open the catalog while `wyreboxd` runs (#332).
- There is no supported catalog rebuild command; the troubleshooting runbook
  describes a manual rebuild (#333).
