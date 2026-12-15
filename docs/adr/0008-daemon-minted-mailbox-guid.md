# ADR 0008: Daemon-Minted Mailbox GUID

## Status

Accepted and implemented for issue #367. Stacked PRs implemented it in
order: journal record (#408), schema and replay (#409), minting and adoption
for ordinary mailboxes (#410), derived views (#413), daemon API (#414), and the
Dovecot plugin. The contracts describe the implemented design.

## Context

`wyrebox_dovecot_mailbox_get_metadata` answers `MAILBOX_METADATA_GUID` with
`mail_generate_guid_128_hash (box->vname, ...)`. The GUID therefore depends
on the IMAP-visible name: INBOX has the same GUID in every account, and a
future rename (#314) would change it. AGENTS.md makes WyreBox the owner of
mailbox identity, but no WyreBox component records a mailbox GUID.

Mailboxes are created implicitly. Delivery materialization inserts the
account INBOX with `INSERT OR IGNORE` and resolves its id as an existing
INBOX row or `inbox:<account>`; APPEND resolves an unmaterialized INBOX the
same way; derived-view refresh inserts `derived_views` rows directly into
DuckDB. No journal record announces a mailbox, so the journal cannot
reproduce a minted identity today. `derived_views` rows are not rebuilt from
the journal at all.

Hashing a daemon identifier, such as `kind:mailbox_id` or the account plus
the identifier, was considered and rejected: a deleted and recreated mailbox
with the same identifier would receive the same GUID, and the INBOX
identifier is a fixed spelling. Before this ADR amended it, ADR 0003 stated
that the storage ID is the only UUIDv7 that `wyreboxd` generates.

## Decision

1. **The GUID is a UUIDv7 minted by `wyreboxd` with libchronoid.** It is
   independent of the mailbox name, unique across accounts, stable across
   sessions, daemon restart, a full catalog rebuild, and a future rename, and
   it is never reused for another mailbox or a later incarnation of the same
   name. Its canonical form is lowercase 36-character UUID text in the
   journal, DuckDB, and the daemon API.

2. **Journal record `MailboxIdentityAssigned`.** Its payload is
   `account_id`, `namespace_kind` (`mailbox` or `derived_view`),
   `namespace_id` (the `mailbox_id` or `view_id`), and `mailbox_guid`. It
   carries no mailbox name and no origin marker, so it never goes stale on
   rename and is deterministic whether the identity was created or adopted.
   The decoder validates the text form strictly (lowercase hex, hyphen
   positions, version 7, RFC 9562 variant) without libchronoid.

3. **Appended before the first record that needs it, as its own append.**
   WyreBox has no atomic multi-record append, so the identity is a separate
   durable append that precedes the delivery, APPEND, or view membership that
   uses the mailbox. This ordering holds for mailboxes first used after the
   upgrade; identities adopted at startup (item 10) follow the earlier records
   of their pre-upgrade mailboxes. A crash between the two leaves an identity
   without a mailbox row, which is valid; a retry finds the identity and does
   not mint again. A failed identity append makes the request a temporary
   failure. Carrying the GUID inside `MessageDelivered` or `MessageAppended` was
   rejected because adoption, derived views, and a future CREATE would still
   need a standalone record.

4. **One daemon-owned minter prevents duplicates.** A
   `WyreboxMailboxIdentityMinter` GObject owns an in-memory registry of
   `(account_id, namespace_kind, namespace_id)` keys that already have an
   identity, rebuilt from the journal at startup, and one mint mutex. Minting
   checks the registry, appends through `wyrebox_journal_writer_append_guarded`
   (the payload callback returns `NULL` when the key already exists), and then
   records the key, all under the mint mutex. The UUID generator is an injected
   function: only `wyreboxd-main.c` wires `chronoid_uuidv7_new`, and tests
   inject a deterministic generator. Concurrent first deliveries serialize on
   the mint mutex; a Postfix retry finds the key present. Lock order is the
   request-router route lock (ADR 0006), which mutating requests such as
   delivery, APPEND, and fact mutation hold, then the delivery materialization
   lock (`WyreboxDaemonDeliveryMaterialization.lock`), then the APPEND
   service's DuckDB `connection_mutex` where that path holds it, then the mint
   mutex, then the journal append lock. Nothing takes the route lock while
   holding a later lock. Derived-view refresh and the fact-mutation view
   materialization take the materialization lock, open their DuckDB
   transaction, and then take the mint mutex and the append lock; the
   fact-mutation service enters the materialization lock through
   `wyrebox_daemon_delivery_materialization_run_exclusive()` only after its
   fact and audit records are appended on the request path. Nothing takes the
   route lock, the materialization lock, `connection_mutex`, or a DuckDB
   transaction while holding the mint mutex, and the guarded callback does not
   read the durable end. The derived-view materializer mints through an
   injected identity hook; only a caller whose operations are serialized with
   catch-up replay may install it, because the hook's row is written on the
   materializer's own connection while catch-up writes the same table.

5. **Minting happens only on write paths and at startup.** Mint points are
   delivery (the shared pipe and LMTP ingestion path), APPEND to a destination
   that has no identity (an account's never-materialized INBOX, or a mailbox
   that predates adoption), derived-view materialization (Wirelog refresh or
   fact mutation), startup adoption, and a future CREATE. Derived-view minting
   is tied to the single `derived_views` insert site in the derived-view
   materializer, through its identity hook (item 4). `wyreboxd` installs the
   hook on the Wirelog views' materializer, whose refresh runs under the
   materialization lock. The fact-mutation service installs it on its view
   materialization through
   `wyrebox_daemon_fact_mutation_service_set_view_identity()`, which then runs
   that materialization under the materialization lock (item 4), so a view the
   fact-mutation path writes first gets its identity in the same DuckDB
   transaction as its `derived_views` row. The function cannot be removed once
   installed. `wyreboxd` does not configure the fact-mutation view path today
   and must install the function before it does. A fact-mutation service
   configured without it, as some tests do, does not mint; a view row it writes
   first gets its identity at the next Wirelog refresh of that view, if it is
   also a configured Wirelog view, or at startup adoption. The delivery and
   APPEND key uses the same INBOX resolution helper as delivery
   materialization, so the minted key always matches the materialized
   `mailbox_id`. COPY and MOVE never mint because their destination must
   already exist. LIST, SELECT, and STATUS never mint, and the delivery
   materializer never mints, so replay stays deterministic.

6. **Derived views mint when the registry lacks the key, never because
   DuckDB lacks a row.** After a catalog rebuild every `derived_views` row is
   new to DuckDB, but the journal-built registry still holds their keys, so no
   new identity is appended and the GUID is preserved.

7. **Catalog table `mailbox_identities`.** It is keyed by `(account_id,
   namespace_kind, namespace_id)` like `mailbox_uid_state`, stores
   `mailbox_guid` as `NOT NULL UNIQUE`, and records the journal offset and
   sequence of the identity record. A row exists only once an identity was
   minted, so no in-place backfill or `mailboxes` / `derived_views` rebuild is
   needed. Catch-up replay writes the row; derived-view materialization also
   writes the identical row early, as item 9 describes, and nothing else writes
   the table. `mailbox_id` and the `inbox:<account>` spelling do not change,
   because committed journal records reference them. Schema version 13 adds
   only this table and preserves the checkpoint.

8. **Replay is first-wins and independent of holds.** Identity records are
   applied in journal order, before the held-account check, and are
   idempotent. A later record for an existing key is ignored, as for
   `FactsExtracted`. A row that derived-view refresh wrote early (item 9) is
   the row replay would write, so replay finds the key present and writes
   nothing; the checkpoint moves as for any other identity record. A record
   whose key is absent but whose GUID is already bound to another key is
   corruption and fails with `G_IO_ERROR_INVALID_DATA`; it is never silently
   dropped. A decode failure is corruption, not a business hold. Identity
   records never hold an account, so they do not change the checkpoint
   invariant of ADR 0003.

9. **Identity becomes visible before the mailbox does.** Startup order is
   replay and catch-up, adoption, then another catch-up pass that applies the
   adopted identities, then the socket opens; if that pass fails, startup
   fails. Derived-view refresh mints and applies identities for new views
   before it inserts their `derived_views` rows. When `wyreboxd` installs the
   identity hook (item 5), every derived-view materializer operation that
   writes a `derived_views` row first ensures the view's identity and writes
   its `mailbox_identities` row in the same DuckDB transaction as the
   `derived_views` row, at the journal offset and sequence of the key's first
   identity record, exactly as catch-up replay would write it; an existing view
   without a row gets one the same way. A refresh that rolls back after minting
   leaves an orphan identity record, which a later catch-up applies. A view
   whose catalog row holds a GUID different from the journal's is corruption
   and fails with `G_IO_ERROR_INVALID_DATA`. A mailbox row without an identity
   row is therefore a transient state: the read path writes nothing and reports
   a temporary failure rather than a substitute GUID, and the materializer's
   own catch-up and retry apply the identity once its record exists. A view row
   written by a fact-mutation service without the identity function (item 5),
   which `wyreboxd` never configures, has no record until the next Wirelog
   refresh of that view or startup adoption.

10. **Automatic startup adoption.** After the first catch-up `wyreboxd`
    appends an identity for every key without one: existing `mailboxes` and
    `derived_views` rows, INBOXes of accounts named by `MessageDelivered`
    version 3 or later records, and the `mailbox_id` of `MessageAppended`
    records. The journal keys come from the minter's registry rebuild
    (item 4), which reports every record it reads, so startup reads the
    journal prefix once for the registry and adoption. When records were
    appended after the rebuild, such as identities the first catch-up's
    refresh minted, adoption re-validates the last record the rebuild read
    and reads only those records; otherwise it reads nothing. The keys are
    not persisted: every start checks the whole journal prefix, so a
    restored journal prefix is adopted again. The first catch-up's refresh
    already gives configured views their identities, so adoption covers
    views it did not refresh: views no longer configured and views of held
    accounts. Records without an account can only precede the checkpoint,
    because catch-up already refuses them after it, and their INBOX rows
    already exist. The INBOX of an account whose catalog cannot resolve it,
    such as several rows whose names differ from `INBOX` only in case
    (#323), is skipped with a warning: delivery materialization holds the
    account, and its INBOX identity is minted once the catalog is fixed.
    Adoption is logged and appends nothing on later restarts.
    Unlike `--initialize-storage`, adoption is automatic: it never creates an
    empty installation, and the plugin cannot serve a mailbox without an
    identity.

11. **Daemon API and plugin.** `MailboxSelectResponse` (used by SELECT and
    STATUS) and `MailboxListEntry` gain `mailboxGuid @7 :Text`. The plugin
    takes the GUID from the select result when the mailbox is open and from
    one cached status call when it is not, converts it with Dovecot's
    `guid_128_from_uuid_string`, and checks version and variant. An empty or
    invalid value fails the metadata request with a temporary error; there is
    no fallback to the name hash. The Dovecot module still does not link
    libchronoid.

12. **Upgrade and downgrade.** Upgrade the daemon before the plugin; an older
    plugin ignores the new field. Downgrade after the first identity record is
    not supported, and in practice not after the first start of the new daemon,
    which migrates the catalog to schema version 13. An older daemon then exits
    with `EX_DATAERR` (65), either because the catalog schema version is newer
    than it supports or because its journal scan stops at
    `MailboxIdentityAssigned` with `unknown-event-type`. The second case is
    logged as `delivery storage is invalid: journal segment <path> does not have
    a recoverable torn suffix`. The older daemon does not truncate the record,
    and the journal is not corrupt. Old journals replay unchanged and are
    adopted. The GUID that Dovecot reports changes once, from the name hash to
    the minted value; ADR 0005 keeps the Dovecot index in memory, so no stale
    GUID is persisted.

13. **UIDVALIDITY stays separate.** Ordinary mailboxes keep UIDVALIDITY 1 and
    views keep their hashed UIDVALIDITY. A future DELETE plus CREATE must use a
    fresh `namespace_id` or a retired marker so the recreated mailbox gets a new
    GUID, and must settle the UIDVALIDITY policy first.

## Alternatives Considered

- **Hash of `kind:mailbox_id` or of the account plus identifier.** Rejected:
  a recreated mailbox with the same identifier gets the same GUID, and the
  INBOX identifier is a fixed spelling.
- **GUID field in `MessageDelivered` and `MessageAppended`.** Rejected:
  adoption, derived views, and CREATE would still need a standalone record.
- **GUID as `mailbox_id`.** Rejected: committed records reference
  `inbox:<account>` and journal records are immutable.
- **`mailbox_guid` column on `mailboxes`.** Rejected: it needs a backfill
  before `NOT NULL` and does not cover `derived_views`.
- **Minting at first SELECT.** Rejected: LIST, SELECT, and STATUS are
  read-only daemon operations.
- **Name-hash fallback in the plugin.** Rejected: it reintroduces the
  cross-account collision.
- **Atomic multi-record append.** Rejected for this issue: the separate
  preceding append is safe because an orphan identity is valid.
- **Explicit adoption command.** Rejected: the plugin fails closed without an
  identity, so every upgraded installation would be unusable until an
  operator ran it.
- **Adoption completion marker in the catalog or journal.** Rejected: a
  catalog marker lets DuckDB decide whether a journal step runs and survives
  a restore of an earlier journal prefix, which must be adopted again; a
  journal marker needs a new event type, and either marker trusts, rather
  than checks, that every later mailbox was minted before its first record.

## Consequences And Known Gaps

- `wyreboxd` generates two kinds of UUIDv7: the storage ID and mailbox GUIDs.
  The libchronoid linkage stays limited to `wyreboxd`.
- Downgrade after the first start of the new daemon (schema version 13 or the
  first identity record) is unsupported.
- Deliveries for a new account append one extra journal record.
- Startup reads the journal once for the identity registry and adoption
  together, in addition to the storage validation scan, both startup
  catch-up passes, and the existing per-delivery full-journal duplicate
  scan.
- Out of scope: mailbox CREATE, RENAME, and DELETE; UIDVALIDITY policy for
  recreated mailboxes; RENAME INBOX and which mailbox keeps the GUID; view
  removal and re-add; streaming `MailboxIdentityAssigned` as a mail event;
  advertising RFC 8474 OBJECTID, which needs a Dovecot 2.4 spike first; and
  faster delivery duplicate detection. Each is a follow-up issue.
