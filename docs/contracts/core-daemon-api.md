# Core Daemon API Contract

## Status

Accepted for issue 0004. This contract defines only the first API slice for the
core daemon API transport and local access semantics.

## Scope

This contract defines:

- UDS transport and local access assumptions for first-slice client traffic.
- Cap'n Proto envelope/framing categories.
- Request identity and correlation fields exposed to callers.
- Caller-observed success semantics.
- Delivery ingestion operation contract.
- Mailbox LIST/SELECT operation contract.
- Message FETCH operation contract.
- Message SEARCH operation contract.
- Flag/keyword update operation contract.
- Mailbox write operation contract.
- Fact insert/retract mutation operation contract.
- Wirelog predicate query operation contract.
- DuckDB query-template operation contract.
- State authority boundaries for Postfix helpers, Dovecot plugins, and local tools.

It does not define concrete command payload schemas, daemon runtime internals, or
command query implementation.

Error-class semantics are defined by `docs/contracts/error-model.md`.

## Unix Domain Socket Transport

The first API transport is Unix domain socket only, at
`/run/wyrebox/wyrebox.sock`.

- No TCP listener.
- No TLS.
- No HTTP endpoint.
- No remote authentication model.
- No LMTP transport in this slice.

The first transport requirement for this phase is local socket IPC only.

## Local Access And Peer Identity

Postfix helpers, Dovecot plugins, and local tools/skills must connect to
`/run/wyrebox/wyrebox.sock` to access daemon operations.

Where available, peer credential checks are used (for example, Linux peer
credential passing) and local access assumptions are enforced through Unix socket
ownership/group/mode and group-based authorization aligned with Linux runtime
contract expectations.

State access through direct mutable handles in this local access path is not
allowed.

## Cap'n Proto Framing Boundary

Cap'n Proto is the first wire format on the socket transport.

Envelope and framing are contract categories in this slice, not concrete field
layouts:

- request frame
- response frame
- error frame
- stream/chunk frame

Only the category taxonomy is defined here, so that transport framing remains
stable while payload schemas are introduced in later slices.

## Request Identity And Correlation

Every request uses request identity at the envelope level:

- required `request_id`.
- `delivery_id` and queue identifiers where available for delivery ingress.
- IMAP operation correlation IDs where the caller stack can supply them.
- durable responses expose operation-specific durable receipts or markers when
  the caller path can surface them. Delivery ingestion's durable receipt is
  defined in its operation contract below.

These identifiers are used for log correlation, retry de-duplication support, and
error-path inspection.

## Caller-Observed Success Semantics

Caller success is defined by a definitive daemon success response for the matching
request identity.

Ambiguous transport outcomes are not caller success:

- response loss,
- connection loss,
- request timeout,
- restart/reconnect interruption.

Even if the daemon may have committed internally before a response loss, the
caller must not treat the operation as success without the definitive response.

Permanent validation or configuration failures remain explicit errors and are not
silently promoted.

## Delivery Ingestion Operation Contract

Delivery ingestion is the first operation contract for Postfix ingress helpers.
It is a daemon API operation over the Cap'n Proto-over-UDS transport; this
section does not define concrete `.capnp` field layouts or generated code.

Every delivery ingestion request carries ingress identity fields:

- required `request_id`;
- required `delivery_id`;
- required caller account identity naming the account whose INBOX receives
  the delivery;
- queue ID when the Postfix caller has one available;
- envelope sender; and
- one or more recipients.

A request without a non-empty account identity is a permanent validation
failure, rejected before anything is stored or journaled.

The raw RFC 5322 message payload has an explicit transfer boundary. The caller
sends the exact payload bytes through the API framing, and `wyreboxd` stores
those bytes as the canonical original message object. Delivery ingestion must
not rewrite raw message bytes for flags, mailbox membership, facts, search, or
virtual views.

A delivery ingestion success response is valid only after both required durable
steps are complete:

- durable raw object-store commit of the canonical original payload; and
- durable append of the corresponding mutation journal entry.

When the account INBOX has no mailbox GUID yet, `wyreboxd` first appends a
durable `MailboxIdentityAssigned` record; if that append fails, the delivery
is a temporary failure (`docs/adr/0008-daemon-minted-mailbox-guid.md`).

The delivery ingestion success response includes a durable receipt with both
`journal_offset` and `journal_sequence`, letting the caller and logs correlate
accepted delivery with the durable mutation position.

Retry and permanent failure semantics are governed by
`docs/contracts/error-model.md`: temporary failures are retryable; permanent
failure is reserved for explicit non-retryable validation, configuration, or
policy errors; and response loss, connection loss, timeout, or other ambiguous
communication is not delivery success.

This operation does not expose arbitrary SQL, write SQL, DuckDB mutation,
Wirelog fact mutation, object-store metadata mutation, or direct journal append
surfaces to helpers. It accepts delivery-ingestion inputs only.

After a durable success, `wyreboxd` materializes the delivery into the
account's INBOX before returning the response when it can. Materialization is
not part of the success condition. If an account's INBOX cannot be
materialized, that account is held and other accounts keep materializing; held
accounts and other failures are retried with exponential backoff from 5 s up
to 5 minutes. A held account at startup does not stop `wyreboxd`. A startup
materialization or catalog preparation failure exits with `EX_DATAERR` when it
is permanent and `EX_TEMPFAIL` when it is transient
(`docs/adr/0003-delivery-materialization-isolation.md`).

The account's INBOX is the catalog mailbox named `INBOX` as IMAP compares it:
the row named exactly `INBOX` if there is one, otherwise the single row whose
name equals `INBOX` ignoring ASCII case, which is reused under its stored name
and id. Several such rows and no exact `INBOX` row make the INBOX ambiguous
until all but one are renamed (`docs/contracts/linux-runtime.md`):
materialization holds the account, startup skips its INBOX identity with a
warning, deliveries to the account fail temporarily before they are journaled
unless its `inbox:<account>` id already has a mailbox identity, and APPENDs to
that fallback id always fail temporarily. Names that match only through
non-ASCII case folding, such as `İNBOX`, are not the INBOX. Delivery does not
consider visibility: a hidden or unselectable INBOX row is still the INBOX, and
the account is held.

## Mailbox List Select Operation Contract

Mailbox LIST and SELECT are the first Dovecot-facing LIST and SELECT calls over
the Cap'n Proto-over-UDS daemon API. This section defines operation behavior
only; it does not define concrete `.capnp` schemas, field layouts, generated
code, or Dovecot backend implementation.

Each mailbox LIST or SELECT request carries request identity and caller/account
identity sufficient for `wyreboxd` to scope mailbox visibility. The caller's
authorized account identity is the outer visibility boundary. A successful LIST
or SELECT response must not return mailbox records outside the authorized
account scope, and authorization failure is reported through the error model
rather than hidden behind direct store access.

Mailbox identity is WyreBox-owned and account scoped:

- ordinary mailboxes are returned with a stable mailbox_id value;
- virtual mailboxes are returned with a stable view_id value; and
- Virtual mailbox identity is first-class WyreBox mailbox identity, not a
  client-side fiction, search-result alias, or Dovecot-only virtual folder.

LIST returns mailbox records suitable for a Dovecot storage backend to translate
into IMAP-visible mailbox listing results. Each returned record includes:

- the mailbox kind, `ordinary` or `virtual`;
- the stable identifier for that kind;
- the stable IMAP-visible name;
- the mailbox GUID;
- the hierarchy delimiter;
- attributes that distinguish selectable from non-selectable mailboxes; and
- children or no-children attributes where the hierarchy state is known.

SELECT opens one ordinary mailbox or virtual mailbox by stable identity or
IMAP-visible account-scoped name and returns selected-mailbox state sufficient
for IMAP serving. The selected-mailbox state includes at minimum:

- mailbox kind and stable identity;
- stable IMAP-visible name;
- mailbox GUID;
- `UIDVALIDITY`; and
- `UIDNEXT`.

SELECT and STATUS by a name equal to `INBOX` ignoring ASCII case open the
account INBOX by the same rule as delivery and return its stored name; several
case variants without an exact `INBOX` row are ambiguous. LIST returns stored
names unchanged; the Dovecot plugin shows any ASCII case of `INBOX` as `INBOX`.

The mailbox GUID is the UUIDv7 minted by `wyreboxd` on a write path or at
startup (`docs/adr/0008-daemon-minted-mailbox-guid.md`); LIST and SELECT never
mint it. A mailbox whose identity is not yet materialized is a transient state
reported as a temporary failure, not answered with a substitute GUID. A LIST
that would return such a mailbox fails as a whole for the account with a
temporary failure; it never omits the entry, because an omitted entry would
look like a deleted mailbox. A LIST whose `namespacePrefix` excludes that
mailbox still succeeds. STATUS returns the same response as SELECT and follows
the same rule. A stored GUID that is not canonical lowercase UUIDv7 text is
corrupt daemon state and is a permanent failure. The response carries the GUID
as `mailboxGuid`; an empty `mailboxGuid` means the response came from a daemon
that predates mailbox identities, and a reader treats it as a temporary
failure rather than inventing a GUID. A reader that receives a non-empty value
that is not a canonical UUIDv7 also treats it as a temporary failure (ADR 0008
item 11).

The Dovecot plugin reports this GUID as the mailbox GUID (IMAP
`STATUS (X-GUID)`): from the SELECT response of an open mailbox, otherwise from
one STATUS request per mailbox object. It never derives a GUID from the
mailbox name. An empty `mailboxGuid` makes the GUID request fail with
`NO [UNAVAILABLE]`, and a non-canonical one with `NO [SERVERBUG]`; both are
temporary. Only GUID requests fail. With the plugin configured as in
`tests/dovecot/test-dovecot-imap-real-daemon.c`, `LIST ... RETURN (STATUS
(X-GUID))` completes without STATUS lines for the affected mailboxes, and LIST,
STATUS without `X-GUID`, SELECT, FETCH, STORE, COPY, APPEND, SEARCH, and
EXPUNGE keep working. Other Dovecot components that read the mailbox GUID, such
as full-text search, replication, or doveadm lookups by GUID, may fail
temporarily for the affected mailbox. With `imap_metadata = yes`, GETMETADATA
on a mailbox also needs its GUID and fails the same way. The plugin logs the
first empty `mailboxGuid` of each mail storage (once per IMAP session with a
single WyreBox namespace) as an error that names the mailbox and asks to
upgrade `wyreboxd`, and later ones only at debug level; a non-canonical value
is logged on every request that needs the GUID.

Additional Dovecot status fields, such as message counts, unseen counts,
highest MODSEQ, special-use attributes, subscription state, or namespace policy
may be added by later operation slices without changing the ownership boundary
defined here.

Mailbox LIST and SELECT error behavior is governed by
`docs/contracts/error-model.md`:

- a mailbox absent from the authorized account scope is `not found`;
- account or mailbox authorization failure is an authorization/permission
  outcome;
- SELECT of a non-selectable hierarchy or container is Conflict as an
  operation-aware selection-state conflict, not success; and
- temporary backend failure remains a temporary failure visible to the Dovecot
  caller path.

LIST and SELECT are read-only daemon operations. They do not append mutation
journal records, and they do not mutate DuckDB, Wirelog, object-store metadata,
or journal state. They may read daemon-owned materialized state and derived view
state to describe ordinary and virtual mailbox visibility, but they do not
refresh Wirelog facts or directly write derived memberships.

This operation does not expose arbitrary SQL, write SQL, DuckDB mutation,
Wirelog mutation, object-store metadata mutation, direct journal append, or
direct journal write surfaces to Dovecot plugins or local callers. It accepts
mailbox LIST/SELECT inputs only.

## Message Fetch Operation Contract

Message FETCH is a Dovecot-facing FETCH call over the Cap'n Proto-over-UDS
daemon API. This section defines operation behavior only; it does not define
concrete `.capnp` schemas, field layouts, generated code, or Dovecot backend
implementation.

Every FETCH request carries request and caller identity sufficient for
`wyreboxd` to authorize and correlate the operation:

- required `request_id`;
- Dovecot/IMAP operation correlation ID where the caller stack can supply one;
- caller/account identity;
- stable selected-mailbox identity for an ordinary mailbox or virtual mailbox;
  and
- mailbox-scoped UID or equivalent message reference within that selected
  mailbox context.

The caller/account identity scopes all access. FETCH must not return messages
outside the authorized selected mailbox or virtual mailbox view. A message
reference is valid only inside the selected mailbox identity supplied by the
request; the same raw message may have different mailbox-scoped references in
ordinary and virtual mailbox contexts.

FETCH retrieves the byte-for-byte original RFC 5322 message from the canonical
object selected through daemon-owned mailbox state. It may use daemon-owned
materialized state, indexes, or caches to resolve the stable selected-mailbox
identity and message reference to the canonical object, but the returned body
bytes are the original immutable message bytes. FETCH must not rewrite raw bytes
for flags, facts, search, or virtual views.

Body bytes are returned with stream/chunk response framing. Each body chunk is
correlatable to the original `request_id` and selected message reference, and
the stream ends with a definitive end response or definitive error response for
that request/message. A caller must not infer success from partial chunks alone.

FETCH error behavior is governed by `docs/contracts/error-model.md`:

- an absent mailbox, selected mailbox outside the authorized scope, or absent
  message reference in scope is `not found`;
- account, mailbox, or view authorization failure is `permission denied`;
- invalid selected-mailbox state, stale selection context, or a message
  reference that is not valid for that selected mailbox is `conflict`;
- transient object storage, materialized-state, or daemon API failures are
  `temporary backend failure` in the Dovecot caller path; and
- ambiguous transport outcomes are not success.

FETCH is a read-only daemon operation. It does not append mutation journal
records, and it does not mutate DuckDB, Wirelog, object-store metadata, raw
objects, or journal state. It reads only enough daemon-owned state to authorize
the selected mailbox context, resolve the requested message, and stream the
canonical object bytes.

This operation does not expose arbitrary SQL, write SQL, DuckDB mutation,
Wirelog mutation, object-store metadata mutation, raw object rewrite, direct
journal append, direct journal write, or mutation journal append surfaces to
Dovecot plugins or local callers. It accepts message FETCH inputs only.

## Message Search Operation Contract

Message SEARCH is a Dovecot-facing SEARCH call over the Cap'n Proto-over-UDS
daemon API. This section defines operation behavior, the search criteria, and
the result encoding; the request layout is `MessageSearchRequest` in
`wyrebox/wyrebox-daemon-api.capnp`. It does not define generated code or the
Dovecot backend implementation.

Every SEARCH request carries request and caller identity sufficient for
`wyreboxd` to authorize and correlate the operation:

- required `request_id`;
- Dovecot/IMAP operation correlation ID where the caller stack can supply one;
- caller/account identity;
- stable selected-mailbox identity for an ordinary mailbox or virtual mailbox;
  and
- selected-mailbox `UIDVALIDITY` or equivalent selection epoch.

The caller/account identity scopes all access. The selected mailbox identity,
`UIDVALIDITY`, and selection epoch are the authorization and state boundary.
SEARCH must not return results outside the authorized selected ordinary mailbox
or virtual mailbox view.

SEARCH criteria are IMAP-derived search criteria supplied as daemon operation
inputs, not arbitrary SQL or raw DuckDB query strings: Dovecot plugins request
IMAP-search behavior from `wyreboxd`; they do not submit database or Datalog
query text. A request names the namespace kind of the selected mailbox
(ordinary mailbox or virtual mailbox) and carries a list of typed criteria, all
of which must match:

- `subjectContains` and `fromContains` are substring matches against decoded
  Subject and From metadata that fold ASCII letters only, like
  `messages.subject_contains.v1`. Non-ASCII letters, and the characters `%`,
  `_`, and `\`, match literally.
- `senderDomain` matches the normalized sender domain exactly after ASCII
  lowercasing.
- `sentSince` (inclusive) and `sentBefore` (exclusive) bound the decoded Date
  header in Unix microseconds. Messages without a decoded date never match
  them.

An empty criteria list matches every visible message in the selected mailbox.
A request carries at most 16 criteria, and every text criterion is non-empty
valid UTF-8 of at most 256 bytes without control characters. Other requests are
invalid arguments, which the daemon reports as `permanent failure`.

SEARCH returns mailbox-scoped UIDs or equivalent mailbox-scoped message
references suitable for Dovecot, not raw object-store keys as client-visible
result identity. A matching raw message object may therefore have different
returned identities in an ordinary mailbox and in a virtual mailbox. A
successful SEARCH returns one final stream chunk with query ID `message-search`
whose bytes list the matching visible UIDs in ascending order, each as ASCII
decimal followed by a newline; no match returns empty bytes.

For an ordinary selected mailbox, SEARCH evaluates only that selected mailbox's
membership. For a selected virtual mailbox, SEARCH is evaluated within that
virtual view membership, and results remain mailbox-scoped to that view.

SEARCH error behavior is governed by `docs/contracts/error-model.md`:

- an absent selected mailbox in the caller's authorized scope is `not found`;
- account, mailbox, or view authorization failure is `permission denied`;
- stale `UIDVALIDITY`, stale selection context, stale selection epoch, or
  invalid selected state is `conflict`;
- transient index, materialized-state, or daemon API failures are
  `temporary backend failure` in the Dovecot caller path; and
- ambiguous transport outcomes are not success.

SEARCH is a read-only daemon operation. It does not append mutation journal
records, and it does not mutate DuckDB, Wirelog, object-store metadata, raw
objects, or journal state. It may read daemon-owned indexes/materialized state
needed to authorize the selected mailbox and evaluate the requested IMAP-derived
criteria.

This operation does not expose arbitrary SQL, write SQL, direct DuckDB query
execution, Wirelog mutation/query, object-store metadata mutation, direct
journal append/write, or mutation journal append surfaces to Dovecot plugins or
local callers. It accepts message SEARCH inputs only.

## Flag Keyword Update Operation Contract

Flag/keyword update is a Dovecot-facing STORE-style mutation over the Cap'n
Proto-over-UDS daemon API. This section defines operation behavior only; it
does not define concrete `.capnp` schemas, field layouts, generated code, or
Dovecot backend implementation.

Every flag/keyword update request carries request and caller identity
sufficient for `wyreboxd` to authorize and correlate the operation:

- required `request_id`;
- Dovecot/IMAP operation correlation ID where the caller stack can supply one;
- caller/account identity;
- stable selected-mailbox identity for an ordinary mailbox or virtual mailbox;
- selected-mailbox `UIDVALIDITY` or equivalent selection epoch; and
- one mailbox-scoped UID, or a homogeneous list of mailbox-scoped UIDs, as the
  message reference within that selected mailbox context.

The caller/account identity scopes all access. The selected mailbox identity
and mailbox-scoped UID/message reference are the mutation boundary. A
flag/keyword update must not affect messages outside the authorized selected
mailbox or virtual mailbox view, even when the same raw message object appears
in multiple ordinary or virtual mailbox contexts.

Flag/keyword update supports operation types for requested IMAP system flag and
user keyword changes:

- set the supplied system flags and user keywords;
- clear the supplied system flags and user keywords; and
- replace the current mailbox-scoped system flag and user keyword set with the
  supplied values.

A request may target many UIDs of one selected mailbox that share the same mode,
system flags, and user keywords. The UID list is at most 65535 entries and must
be strictly ascending. A single-UID request remains valid.

User keywords are RFC 3501 atoms (ASCII). SET, CLEAR, and REPLACE match user
keywords case-insensitively and keep the first stored spelling. System flags
remain exact IMAP flag names.

The operation changes daemon-owned mailbox membership state only. It never
rewrites raw RFC 5322 objects, never alters canonical object bytes, and never
stores flags or keywords inside the raw message object.

Dovecot-visible success is valid only after the corresponding flag/keyword
mutation has reached the durable mutation-journal boundary. A success response
includes `journal_offset` or an equivalent durable marker so the Dovecot caller
path and logs can correlate the accepted mutation with durable state. A
multi-UID success may also report per-UID `accepted`, `gone`, and
`failed_permanent` results in the summary. Only accepted UIDs are journaled.

Flag/keyword update error behavior is governed by
`docs/contracts/error-model.md`:

- an absent mailbox or selected mailbox outside the authorized scope is
  `not found`;
- for a single-UID request, an absent message reference in scope is
  `not found`;
- for a multi-UID request, absent UIDs are listed as `gone` on success and do
  not fail the whole request;
- account, mailbox, message, or view authorization failure is
  `permission denied`;
- stale `UIDVALIDITY`, stale selected-mailbox context, invalid selected state,
  or a message reference that is not valid for that selected mailbox is
  `conflict`;
- transient mutation-journal, materialized-state, or daemon API failure is
  `temporary backend failure` in the Dovecot caller path; and
- ambiguous transport outcomes are not success.

Flag/keyword update is daemon-mediated. It may cause daemon-owned journaled
flag/keyword state mutation only through this operation. It does not expose
arbitrary SQL, write SQL, DuckDB mutation, Wirelog mutation, object-store
metadata mutation, raw object rewrite, direct journal append, direct journal
write, or direct object-store/journal mutation surfaces to Dovecot plugins or
local callers. It accepts flag/keyword update inputs only.

## Mailbox Write Operation Contract

Mailbox write covers Dovecot-facing APPEND, COPY, MOVE, and EXPUNGE over the
Cap'n Proto-over-UDS daemon API. This section defines operation behavior only;
it does not define concrete `.capnp` schemas, field layouts, generated code, or
Dovecot backend implementation. Membership, UID, and object immutability rules
are owned by `docs/contracts/mailbox-storage-model.md`.

Every mailbox-write request carries request and caller identity sufficient for
`wyreboxd` to authorize and correlate the operation:

- required `request_id`;
- Dovecot/IMAP operation correlation ID where the caller stack can supply one;
- caller/account identity matching the Dovecot session account;
- for each ordinary mailbox the operation reads or writes, that mailbox's
  ordinary identity and `UIDVALIDITY`; and
- for COPY that reads a virtual mailbox as source, that virtual mailbox's
  identity, kind, and `UIDVALIDITY`, plus the destination ordinary mailbox
  identity and `UIDVALIDITY`.

Caller identity must be the Dovecot plugin path. Other callers receive
`permission denied`. Virtual mailboxes are read-only for mailbox write: APPEND,
COPY, MOVE, or EXPUNGE that names a virtual mailbox as a write destination, and
MOVE or EXPUNGE that names a virtual mailbox as a source, are
`permission denied`. COPY may use a virtual mailbox as a source when the view
UID resolves to an existing message; the destination must still be an ordinary
mailbox.

### EXPUNGE

EXPUNGE removes listed mailbox-scoped UIDs from an ordinary mailbox by
membership change only. It never rewrites or deletes the raw RFC 5322 object.
Visibility is recorded with a tombstone (`is_visible` becomes false) so journal
replay of membership records stays idempotent across held-account catch-up
passes. UIDNEXT and UIDVALIDITY are unchanged; tombstoned UIDs are never reused.

The daemon API takes an explicit ascending UID list and does not inspect
`\Deleted`. IMAP EXPUNGE and CLOSE select `\Deleted` messages in Dovecot before
calling the daemon; UID EXPUNGE and MOVE pass explicit UIDs. Requested UIDs that
are already absent are omitted from the durable record; when every requested UID
is already absent, the call succeeds without appending a journal record.

### COPY and MOVE

COPY adds an existing message to a destination ordinary mailbox with a newly
assigned UID and does not duplicate or rewrite the raw object. MOVE is one
journaled mutation that performs COPY and then tombstones the source
memberships. Destination UIDs are reserved under the daemon mutation lock after
a fresh catch-up, are carried in the durable journal payload, and are returned
in the success response for APPENDUID/COPYUID. Materialization must apply those
payload UIDs in journal order; a mismatch holds the account.

A multi-UID COPY or MOVE is one journaled record with an item index. Item count
is bounded so the request fits the Cap'n Proto frame; oversized sets are
`permanent failure` (Dovecot `[LIMIT]`). Source UIDs that are not visible are
`not found` and nothing is journaled. Only the MOVE record removes MOVE source
memberships, including same-mailbox MOVE; a following Dovecot source-side
EXPUNGE must not independently expunge those UIDs if the MOVE failed.

### APPEND

APPEND ingests client-supplied RFC 5322 bytes into an ordinary mailbox with
optional flags, keywords, and internal date. It has the same durability
guarantee as delivery: the content-addressed raw object is durable before the
journal append is durable, and caller-observed success requires both. APPEND
does not reuse the delivery event shape; it is a distinct journaled mutation
with an assigned destination UID. There is no APPEND idempotency key; a
retried ambiguous transport outcome may create a second membership. The object
store still content-address deduplicates identical bytes.

APPEND size is bounded by the daemon frame limit (4 MiB) minus a fixed
envelope reserve. Oversized messages are `permanent failure` and map to
Dovecot `[LIMIT]`. Chunked upload is out of scope for this contract. Invalid
RFC 5322 that cannot be parsed for required metadata is `permanent failure`.
APPEND to an account INBOX that has not yet been materialized resolves the
INBOX identity the same way delivery materialization does; it does not require
a prior CREATE. When that INBOX has no mailbox GUID yet, APPEND first appends
its `MailboxIdentityAssigned` record, as delivery does.

MULTIAPPEND (several messages in one IMAP APPEND) is not atomic: each message
is its own durable request. A partial commit-time failure may leave earlier
messages durable while later ones fail.

### Success, errors, and mediation

Dovecot-visible success is valid only after the corresponding mutation has
reached the durable mutation-journal boundary. A success response includes
`journal_offset` or an equivalent durable marker, destination `UIDVALIDITY`,
and any assigned or expunged UIDs the caller needs for APPENDUID, COPYUID, or
EXPUNGE reporting.

Mailbox-write error behavior is governed by `docs/contracts/error-model.md`:

- an absent ordinary mailbox, or a COPY/MOVE source UID that is not visible, is
  `not found` (EXPUNGE of already-absent UIDs remains success as above);
- account mismatch, wrong caller, or a virtual-mailbox write path is
  `permission denied`;
- stale `UIDVALIDITY` or selected-mailbox epoch is `conflict`;
- held materialization, journal I/O, or object-store I/O is
  `temporary backend failure`;
- bad UID lists, flags, keywords, size, or RFC 5322 input is
  `permanent failure`; and
- ambiguous transport outcomes are not success.

Mailbox write is daemon-mediated. It may cause daemon-owned journaled
membership and append mutations only through these operations. It does not
expose arbitrary SQL, write SQL, DuckDB mutation, Wirelog mutation,
object-store metadata mutation, raw object rewrite, direct journal append,
direct journal write, or direct object-store/journal mutation surfaces to
Dovecot plugins or local callers. It accepts mailbox-write inputs only.

## Fact Insert Retract Mutation Operation Contract

Fact insert/retract mutation is an explicit daemon operation for authorized
local tools/skills over the Cap'n Proto-over-UDS daemon API. It is not a
Dovecot IMAP client operation, and Dovecot plugins do not use it to implement
ordinary IMAP LIST, SELECT, FETCH, SEARCH, STORE, or mailbox visibility.

This section defines operation behavior only; it does not define concrete
`.capnp` schemas, field layouts, generated code, Wirelog integration, or
storage/query implementation.

Every fact mutation request carries request and caller identity sufficient for
`wyreboxd` to authorize, audit, and correlate the operation:

- required `request_id`;
- caller/tool identity;
- authorization/audit identity; and
- optional operation correlation supplied by the local tool/skill.

The operation input is one or more structured fact records. Each fact record
uses a known predicate/catalog identity and typed arguments defined by daemon
catalog state. The operation type is explicit: insert or retract. The request
accepts structured fact mutation inputs only; no arbitrary Wirelog or Datalog
text is accepted.

Only authorized callers may mutate facts. Predicate/catalog scope controls
which facts can be inserted or retracted by each caller/tool identity. A caller
authorized for one predicate, catalog, account, tenant, source, or operational
scope must not be able to mutate facts outside that scope through this
operation.

Success is valid only after the corresponding fact mutation has reached durable
mutation journal append. A success response includes `journal_offset` or an
equivalent durable marker so the local tool/skill path and audit logs can
correlate the accepted fact mutation with durable state.

Fact insert/retract error behavior is governed by
`docs/contracts/error-model.md`:

- an unauthorized caller or predicate scope failure is `permission denied`;
- retracting an absent or non-matching fact maps to not found or conflict,
  depending on the operation-aware retract semantics selected by the concrete
  schema slice;
- non-retryable validation, catalog, or type errors are `permanent failure`;
- transient journal, Wirelog, materialized-state, or daemon API failures are
  `temporary backend failure`; and
- ambiguous transport outcomes are not success.

Fact mutation is daemon-mediated. It may cause daemon-owned
fact/Wirelog-derived state mutation only through this explicit operation. It
does not expose arbitrary Datalog/Wirelog mutation text, SQL/write SQL, direct
DuckDB writes, object-store metadata mutation, direct journal append/write, or
direct Wirelog mutable handles to callers. It accepts fact insert/retract
inputs only.

Concrete fact mutation `.capnp` schemas and field layouts are deferred.
Concrete Wirelog predicate query `.capnp` schemas and field layouts are
deferred. DuckDB query-template operation is separate.

## Wirelog Predicate Query Operation Contract

Wirelog predicate query is a read-only daemon operation for authorized local
tools/skills over the Cap'n Proto-over-UDS daemon API. It is not a Dovecot IMAP
client operation, not a fact mutation operation, and not a DuckDB query-template
operation.

This section defines operation behavior only; it does not define concrete
`.capnp` schemas, field layouts, generated code, Wirelog integration, query
planner behavior, or query execution implementation.

Every Wirelog predicate query request carries request and caller identity
sufficient for `wyreboxd` to authorize, audit, and correlate the operation:

- required `request_id`;
- caller/tool identity;
- authorization/audit identity; and
- optional operation correlation supplied by the local tool/skill.

The operation input is structured query identity and typed bindings. Each
request identifies a known predicate/catalog entry and supplies typed bound
arguments and typed variables as operation inputs. Typed bound arguments
constrain the facts that may match. Typed variables define which positions are
returned in result bindings. The request accepts structured predicate query
inputs only; no arbitrary Wirelog, Datalog, or rule text is accepted.

Only authorized callers may query predicates and facts. Authorization scope
controls the caller/tool identity, predicate, catalog, account, tenant, source,
and operational scope that may be queried. A caller authorized for one
predicate, catalog, account, tenant, source, or operational scope must not be
able to query facts outside that scope through this operation.

Successful query results return structured tuples or variable bindings. Each
result is correlated with the predicate/catalog identity that was queried and
returns typed values according to daemon catalog state. Results may be bounded,
pageable, or streamed by later concrete payload slices. If streamed result
chunks or cursors are used, every chunk and cursor is correlatable to the
original `request_id` and query identity, and completion requires a definitive
end response or definitive error response for that request/query. A caller must
not infer success from partial chunks alone.

Wirelog predicate query error behavior is governed by
`docs/contracts/error-model.md`:

- an unauthorized caller or predicate scope failure is `permission denied`;
- an unknown predicate/catalog is `not found` or `conflict` according to
  operation-aware catalog semantics selected by the concrete schema slice;
- a disabled predicate/catalog is `conflict` when catalog state exists but is
  not queryable for this operation;
- non-retryable validation, type, or catalog errors are `permanent failure`;
- transient Wirelog, materialized-state, or daemon API failures are
  `temporary backend failure`; and
- ambiguous transport outcomes are not success.

Wirelog predicate query is read-only. It does not insert or retract facts, does
not append mutation journal records, and does not mutate DuckDB, Wirelog state,
object-store metadata, raw objects, or journal state. It may read daemon-owned
Wirelog-derived state and materialized facts needed to authorize and evaluate
the structured predicate query.

This operation does not expose arbitrary Datalog/Wirelog query text, arbitrary
SQL, write SQL, direct DuckDB query execution, direct Wirelog mutable handles,
object-store metadata mutation, direct journal append/write, or mutation
journal append surfaces to callers. It accepts Wirelog predicate query inputs
only.

Concrete Wirelog predicate query `.capnp` schemas and field layouts are
deferred. The safe DuckDB query-template operation is separate.

`wyreboxd` registers the fact mutation and Wirelog predicate query operations.
A committed fact insert or retract refreshes the rule-derived virtual
mailboxes of its account before the response is sent. When virtual mailboxes
are configured, predicate queries evaluate the configured rules file against
the account's active facts; `docs/contracts/linux-runtime.md` describes the
configuration.

## DuckDB Query Template Operation Contract

The DuckDB query-template operation is a read-only daemon operation for
authorized local tools/skills over the Cap'n Proto-over-UDS daemon API. It is
not a Dovecot IMAP client operation, not a Wirelog predicate query operation,
and not a mutation operation.

This section defines operation behavior only; it does not define concrete
`.capnp` schemas, field layouts, generated code, template catalog
implementation, DuckDB integration, or query execution code.

Every DuckDB query-template request carries request and caller identity
sufficient for `wyreboxd` to authorize, audit, and correlate the operation:

- required `request_id`;
- caller/tool identity;
- authorization/audit identity; and
- optional operation correlation supplied by the local tool/skill.

The operation input is a known query-template/catalog identity plus typed
parameters. Template identity is resolved through daemon-owned catalog state,
and parameters are operation inputs typed according to that catalog. The caller
does not submit arbitrary SQL text, raw DuckDB query strings, write SQL, DDL,
or DML. The boundary is explicit: no arbitrary SQL text, raw DuckDB query
strings, write SQL, DDL, or DML.

Only authorized callers may query templates and data. Authorization scope
controls the caller/tool identity, template, catalog, account, tenant, source,
and operational scope that may be queried. A caller authorized for one
template, catalog, account, tenant, source, or operational scope must not be
able to query templates or data outside that scope through this operation.

Query templates are daemon-owned and cataloged read-only templates. The
operation may read daemon-owned DuckDB materialized state and indexes needed to
evaluate the selected template, but it is not a caller-controlled database
execution surface.

The first metadata search template set is explicitly bounded and account
scoped:

- `messages.by_from_addr.v1(from_addr, limit, offset)` performs an exact match
  against decoded sender address metadata.
- `messages.by_sender_domain.v1(sender_domain, limit, offset)` performs an
  exact match against normalized sender-domain metadata. The search parameter
  is normalized to lowercase ASCII before evaluation.
- `messages.by_subject.v1(subject, limit, offset)` performs an exact,
  case-sensitive match against decoded subject metadata.
- `messages.subject_contains.v1(subject_term, limit, offset)` performs an
  ASCII case-insensitive substring match against decoded subject metadata.
  Non-ASCII letters are compared literally; the template does not attempt
  Unicode case folding or locale-specific matching.
  Search wildcard characters `%`, `_`, and `\` are treated as literal input,
  not as pattern controls.
- `messages.by_date_range.v1(start_unix_us, end_unix_us, limit, offset)`
  returns messages whose decoded date timestamp is in the half-open range
  `[start_unix_us, end_unix_us)`.

Metadata search parameters must be non-empty and must not contain control
characters. `limit` is required and must be between `1` and `100`, inclusive.
`offset` is required, non-negative, and within signed 64-bit range. Metadata
templates exclude rows where the searched metadata field is `NULL`; the date
range template excludes rows where the decoded timestamp is `NULL`. Metadata
template results are ordered by `journal_sequence ASC, message_id ASC` unless a
later versioned template states a different order.

Successful query results return structured rows and columns with typed values.
Result schemas are associated with the query-template/catalog identity selected
for the request. Results may be bounded, pageable, or streamed by later
concrete payload slices. If streamed result chunks or cursors are used, every
chunk and cursor is correlatable to the original `request_id` and
query-template identity, and completion requires a definitive end response or
definitive error response for that request/query. A caller must not infer
success from partial chunks alone.

DuckDB query-template error behavior is governed by
`docs/contracts/error-model.md`:

- an unauthorized caller, template, catalog, account, tenant, or source scope
  failure is `permission denied`;
- an unknown template/catalog is `not found` or `conflict` according to
  operation-aware catalog semantics selected by the concrete schema slice;
- a disabled template/catalog is `conflict` when catalog state exists but is
  not queryable for this operation;
- non-retryable validation, type, parameter, or catalog errors are
  `permanent failure`;
- transient DuckDB, materialized-state, or daemon API failures are
  `temporary backend failure`; and
- ambiguous transport outcomes are not success.

DuckDB query-template operation is read-only. It does not append mutation journal
records, and it does not mutate DuckDB, Wirelog, object-store metadata, raw
objects, or journal state. It may read daemon-owned DuckDB materialized state
needed to authorize and evaluate the structured template query.

`wyreboxd` itself records each query outcome, including denials and unknown
templates, as a daemon audit record in the journal. Audit records are not
mutation records: replay does not derive mailbox, DuckDB, or Wirelog state from
them.

This operation does not expose arbitrary SQL, raw DuckDB query strings, write
SQL, DDL/DML, direct DuckDB query execution, DuckDB mutation, Wirelog
mutation/query, object-store metadata mutation, direct journal append/write, or
mutation journal append surfaces to callers. It accepts DuckDB query-template
inputs only.

Concrete DuckDB query-template `.capnp` schemas and field layouts are
deferred. The template catalog implementation is deferred.

## Mail Event Stream Operation Contract

The mail event stream is a read-only daemon operation that projects one
account's journal records into mail events. Callers must be an admin CLI,
trusted tool, or Dovecot plugin acting for the requested account; other callers
receive `permission denied`.

The stream carries `MessageDelivered`, `FlagChanged`, and
`DerivedViewMembershipChanged` events for the requested account. Audit, fact,
and `MailboxIdentityAssigned` records are not streamed. Events never include
raw message bytes, recipients, header metadata, or object keys.

Each event is UTF-8 text. The first line is `wyrebox-mail-event/1`, followed by
`key=value` lines: `offset`, `sequence`, `event_type`, `account`, then
type-specific fields. Values escape `%`, control characters, and DEL as `%XX`.

The cursor is the journal offset and sequence of the last event a caller has
seen. A zero cursor starts at the beginning of the journal; otherwise each
response carries the first matching event after the cursor. A data chunk has
`end_of_stream` false and its `chunk_index` set to the event's journal offset.
When no further event exists, the response is one empty chunk with
`end_of_stream` true. Reads stop at the journal's durable end, and each request
scans the journal from its start.

## State Authority Boundary

`wyreboxd` remains the only mutable owner in the first architecture slice.
Clients in this API phase are consumers of daemon operations, including:

- Postfix helpers
- Dovecot plugins
- local tools and skills

These callers must not open or mutate DuckDB materialized state, Wirelog state,
object-store metadata, or canonical journal state directly.

State access is mediated by daemon operations only.

GLib/GObject implementation style may be used by future implementers, but this
contract intentionally defines no runtime implementation details.

## Deferred Operation Payloads

Command payload schemas and later query operation groups are deferred to later
issue-0004 units:

- concrete fact mutation `.capnp` schemas and field layouts
- concrete Wirelog predicate query `.capnp` schemas and field layouts
- concrete DuckDB query-template `.capnp` schemas and field layouts
- template catalog implementation

Concrete flag/keyword `.capnp` schemas and field layouts are
deferred. Concrete mailbox-write `.capnp` schemas and field layouts are
deferred. Concrete fact mutation `.capnp` schemas and field layouts are
deferred. Concrete Wirelog predicate query `.capnp` schemas and field layouts
are deferred. Concrete DuckDB query-template `.capnp` schemas and field layouts
are deferred. The template catalog implementation is deferred. In this slice,
no arbitrary write SQL is allowed over the daemon API.

## Out Of Scope

The following are out of scope for this slice:

- concrete Cap'n Proto message layouts
- concrete request/response/error/query payload schemas
- TCP, TLS, HTTP, LMTP, and remote authentication
- Dovecot implementation
- concrete DuckDB query-template schemas
- template catalog implementation
- concrete daemon implementation
- full .capnp generation
- public remote API exposure
- daemon internals, including replay internals and storage-engine startup logic
