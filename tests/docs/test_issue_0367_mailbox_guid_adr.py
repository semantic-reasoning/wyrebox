#!/usr/bin/env python3

from pathlib import Path
import re


REPO_ROOT = Path(__file__).resolve().parents[2]
DOCS = REPO_ROOT / "docs"
ADR_PATH = DOCS / "adr" / "0008-daemon-minted-mailbox-guid.md"
ADR_0003_PATH = DOCS / "adr" / "0003-delivery-materialization-isolation.md"
CONTRACTS = DOCS / "contracts"

REQUIRED_SECTIONS = [
    "# ADR 0008: Daemon-Minted Mailbox GUID",
    "## Status",
    "## Context",
    "## Decision",
    "## Alternatives Considered",
    "## Consequences And Known Gaps",
]


def section_map(text: str) -> dict[str, str]:
    matches = list(re.finditer(r"^## .+$", text, flags=re.MULTILINE))
    sections: dict[str, str] = {}

    for index, match in enumerate(matches):
        start = match.end()
        end = (matches[index + 1].start()
               if index + 1 < len(matches) else len(text))
        sections[match.group(0)] = text[start:end].strip()

    return sections


def assert_matches(text: str, pattern: str, where: str) -> None:
    flexible_pattern = pattern.replace(" ", r"\s+")
    assert re.search(flexible_pattern, text, re.IGNORECASE | re.DOTALL), (
        f"{where} missing contract pattern: {pattern}"
    )


def assert_section_matches(sections: dict[str, str], section: str,
                           pattern: str) -> None:
    assert section in sections, f"missing section: {section}"
    assert_matches(sections[section], pattern, section)


def read(path: Path) -> str:
    assert path.is_file(), f"missing document: {path}"
    return path.read_text(encoding="utf-8")


def check_adr() -> None:
    text = read(ADR_PATH)

    for heading in REQUIRED_SECTIONS:
        assert re.search(rf"^{re.escape(heading)}$", text, re.MULTILINE), (
            f"ADR missing heading: {heading}"
        )

    sections = section_map(text)

    assert_section_matches(sections, "## Status", r"issue #367")
    assert_section_matches(sections, "## Status",
                           r"Accepted and implemented for issue #367")
    assert_section_matches(sections, "## Context",
                           r"mail_generate_guid_128_hash")
    assert_section_matches(sections, "## Context", r"inbox:<account>")

    decision = "## Decision"
    assert_section_matches(sections, decision,
                           r"UUIDv7 minted by `wyreboxd` with libchronoid")
    assert_section_matches(sections, decision,
                           r"never reused for another mailbox")
    assert_section_matches(sections, decision, r"`MailboxIdentityAssigned`")
    assert_section_matches(sections, decision,
                           r"carries no mailbox name and no origin marker")
    assert_section_matches(sections, decision,
                           r"no atomic multi-record append")
    assert_section_matches(sections, decision,
                           r"`WyreboxMailboxIdentityMinter`")
    assert_section_matches(sections, decision,
                           r"only `wyreboxd-main\.c` wires "
                           r"`chronoid_uuidv7_new`")
    assert_section_matches(sections, decision,
                           r"`WyreboxDaemonDeliveryMaterialization\.lock`.*"
                           r"`connection_mutex`.*then the mint mutex, "
                           r"then the journal append lock")
    assert_section_matches(sections, decision,
                           r"single `derived_views` insert site")
    assert_section_matches(sections, decision,
                           r"LIST, SELECT, and STATUS never mint")
    assert_section_matches(sections, decision,
                           r"never because DuckDB lacks a row")
    assert_section_matches(sections, decision, r"`mailbox_identities`")
    assert_section_matches(sections, decision, r"Schema version 13")
    assert_section_matches(sections, decision,
                           r"before the held-account check")
    assert_section_matches(sections, decision,
                           r"bound to another key is corruption")
    assert_section_matches(sections, decision,
                           r"another catch-up pass .* then the socket opens")
    assert_section_matches(sections, decision,
                           r"before it inserts their `derived_views` rows")
    assert_section_matches(sections, decision,
                           r"Catch-up replay writes the row; derived-view "
                           r"materialization also writes the identical row "
                           r"early")
    assert_section_matches(sections, decision,
                           r"wrote early \(item 9\) is the row replay would "
                           r"write, so replay finds the key present and "
                           r"writes nothing")
    assert_section_matches(sections, decision,
                           r"nothing else writes the table")
    assert_section_matches(sections, decision,
                           r"Every derived-view materializer operation that "
                           r"writes a `derived_views` row first ensures the "
                           r"view's identity")
    assert_section_matches(sections, decision,
                           r"orphan identity record, which a later catch-up "
                           r"applies")
    assert_section_matches(sections, decision,
                           r"a GUID different from the journal's is "
                           r"corruption")
    assert_section_matches(sections, decision,
                           r"When `wyreboxd` installs the identity hook "
                           r"\(item 5\), every derived-view materializer "
                           r"operation")
    assert_section_matches(sections, decision,
                           r"Lock order is the request-router route lock "
                           r"\(ADR 0006\)")
    assert_section_matches(sections, decision,
                           r"Derived-view refresh and the fact-mutation view "
                           r"materialization take the materialization lock, "
                           r"open their DuckDB transaction, and then take the "
                           r"mint mutex and the append lock")
    assert_section_matches(sections, decision,
                           r"`wyrebox_daemon_delivery_materialization_"
                           r"run_exclusive\(\)` only after its fact and audit "
                           r"records are appended")
    assert_section_matches(sections, decision,
                           r"only a caller whose operations are serialized "
                           r"with catch-up replay may install it")
    assert_section_matches(sections, decision,
                           r"`wyrebox_daemon_fact_mutation_service_set_view_"
                           r"identity\(\)`, which then runs that "
                           r"materialization under the materialization lock")
    assert_section_matches(sections, decision,
                           r"a view the fact-mutation path writes first gets "
                           r"its identity in the same DuckDB transaction as "
                           r"its `derived_views` row")
    assert_section_matches(sections, decision,
                           r"`wyreboxd` does not configure the fact-mutation "
                           r"view path today and must install the function "
                           r"before it does")
    assert not re.search(r"unhooked|issue #412", sections[decision]), (
        "ADR 0008 still describes the fact-mutation path as unhooked (#412)"
    )
    assert_section_matches(sections, decision,
                           r"Nothing takes the route lock, the "
                           r"materialization lock, `connection_mutex`, or a "
                           r"DuckDB transaction while holding the mint mutex")
    assert_section_matches(sections, decision,
                           r"if it is also a configured Wirelog view, or at "
                           r"startup adoption")
    assert_section_matches(sections, decision,
                           r"apply the identity once its record exists\. A "
                           r"view row written by a fact-mutation service "
                           r"without the identity function \(item 5\), which "
                           r"`wyreboxd` never configures, has no record until "
                           r"the next Wirelog refresh of that view or startup "
                           r"adoption")
    assert_section_matches(sections, decision,
                           r"adoption covers views it did not refresh: views "
                           r"no longer configured and views of held accounts")
    assert_section_matches(sections, decision,
                           r"same DuckDB transaction as the `derived_views` "
                           r"row, at the journal offset and sequence of the "
                           r"key's first identity record")
    assert_section_matches(sections, decision, r"Automatic startup adoption")
    assert_section_matches(sections, decision,
                           r"startup reads the journal prefix once for the "
                           r"registry and adoption")
    assert_section_matches(sections, decision,
                           r"re-validates the last record the rebuild read "
                           r"and reads only those records; otherwise it "
                           r"reads nothing")
    assert_section_matches(sections, decision,
                           r"a restored journal prefix is adopted again")
    assert_section_matches(sections, decision, r"mailboxGuid @7 :Text")
    assert_section_matches(sections, decision,
                           r"`guid_128_from_uuid_string`")
    assert_section_matches(sections, decision,
                           r"no fallback to the name hash")
    assert_section_matches(sections, decision,
                           r"does not truncate the record")
    assert_section_matches(sections, decision,
                           r"does not have a recoverable torn suffix")
    assert_section_matches(sections, decision,
                           r"Downgrade after the first identity record is "
                           r"not supported")
    assert_section_matches(sections, decision, r"UIDVALIDITY stays separate")

    alternatives = "## Alternatives Considered"
    assert_section_matches(sections, alternatives, r"Hash of `kind:mailbox_id`")
    assert_section_matches(sections, alternatives, r"GUID as `mailbox_id`")
    assert_section_matches(sections, alternatives,
                           r"Name-hash fallback in the plugin")
    assert_section_matches(sections, alternatives,
                           r"Adoption completion marker")

    gaps = "## Consequences And Known Gaps"
    assert_section_matches(sections, gaps, r"RENAME INBOX")
    assert_section_matches(sections, gaps, r"OBJECTID")
    assert_section_matches(sections, gaps,
                           r"Startup reads the journal once for the identity "
                           r"registry and adoption together")


def check_contracts() -> None:
    adr_0003 = read(ADR_0003_PATH)
    assert_matches(adr_0003, r"Amended by issue #367", "ADR 0003")
    assert_matches(adr_0003,
                   r"storage ID above and the mailbox GUIDs of "
                   r"`docs/adr/0008-daemon-minted-mailbox-guid\.md` are "
                   r"the only UUIDv7 values", "ADR 0003")
    assert_matches(adr_0003, r"no UUIDv7 dependency is added", "ADR 0003")

    chronoid = read(CONTRACTS / "libchronoid-dependency.md")
    assert "Only `wyreboxd`" in chronoid
    chronoid_sections = section_map(chronoid)
    assert_section_matches(chronoid_sections, "## Purpose",
                           r"mailbox GUIDs minted for ordinary mailboxes and "
                           r"derived views")
    assert_matches(chronoid, r"injected function", "libchronoid contract")

    journal = section_map(read(CONTRACTS / "mutation-journal.md"))
    assert_section_matches(journal, "## Canonical Event Names",
                           r"Replay applies the first record for a key")
    assert_section_matches(journal, "## Durability Semantics",
                           r"`MailboxIdentityAssigned` is a separate durable "
                           r"append")
    assert_section_matches(journal, "## Replay Behavior",
                           r"must not truncate that record")

    schema = section_map(read(CONTRACTS / "core-schema.md"))
    assert_section_matches(schema, "## Stable Identity And Reference Model",
                           r"`mailbox_guid`.*never reused")
    assert_section_matches(schema,
                           "## Restart And Replay Regeneration Expectations",
                           r"`mailbox_identities`, `message_facts`")

    storage = section_map(read(CONTRACTS / "mailbox-storage-model.md"))
    assert_section_matches(storage, "## Ordinary Mailbox Identity",
                           r"mailbox GUID.*never reused")
    assert_section_matches(storage, "## Virtual Mailbox Identity",
                           r"own mailbox GUID")

    api = section_map(read(CONTRACTS / "core-daemon-api.md"))
    assert_section_matches(api, "## Mailbox List Select Operation Contract",
                           r"LIST and SELECT never mint")
    assert_section_matches(api, "## Mailbox List Select Operation Contract",
                           r"A LIST that would return such a mailbox fails "
                           r"as a whole for the account with a temporary "
                           r"failure; it never omits the entry")
    assert_section_matches(api, "## Mailbox List Select Operation Contract",
                           r"A LIST whose `namespacePrefix` excludes that "
                           r"mailbox still succeeds")
    assert_section_matches(api, "## Mailbox List Select Operation Contract",
                           r"STATUS returns the same response as SELECT and "
                           r"follows the same rule")
    assert_section_matches(api, "## Mailbox List Select Operation Contract",
                           r"not canonical lowercase UUIDv7 text is corrupt "
                           r"daemon state and is a permanent failure")
    assert_section_matches(api, "## Mailbox List Select Operation Contract",
                           r"an empty `mailboxGuid` means the response came "
                           r"from a daemon that predates mailbox identities, "
                           r"and a reader treats it as a temporary failure "
                           r"rather than inventing a GUID")
    assert_section_matches(api, "## Mailbox List Select Operation Contract",
                           r"A reader that receives a non-empty value that is "
                           r"not a canonical UUIDv7 also treats it as a "
                           r"temporary failure")
    assert_section_matches(api, "## Mailbox List Select Operation Contract",
                           r"never derives a GUID from the mailbox name")
    assert_section_matches(api, "## Mailbox List Select Operation Contract",
                           r"empty `mailboxGuid` makes the GUID request fail "
                           r"with `NO \[UNAVAILABLE\]`, and a non-canonical "
                           r"one with `NO \[SERVERBUG\]`")
    assert_section_matches(api, "## Mailbox List Select Operation Contract",
                           r"completes without STATUS lines for the affected "
                           r"mailboxes, and LIST, STATUS without `X-GUID`, "
                           r"SELECT, FETCH, STORE, COPY, APPEND, SEARCH, and "
                           r"EXPUNGE keep working")
    assert_section_matches(api, "## Mailbox List Select Operation Contract",
                           r"logs the first empty `mailboxGuid` of each mail "
                           r"storage \(once per IMAP session with a single "
                           r"WyreBox namespace\) as an error .* upgrade "
                           r"`wyreboxd`, and later ones only at debug level; "
                           r"a non-canonical value is logged on every request "
                           r"that needs the GUID")
    assert_section_matches(api, "## Mailbox List Select Operation Contract",
                           r"With `imap_metadata = yes`, GETMETADATA on a "
                           r"mailbox also needs its GUID and fails the same "
                           r"way")
    errors = section_map(read(CONTRACTS / "error-model.md"))
    assert_section_matches(errors, "## Dovecot Visible Mapping",
                           r"empty `mailboxGuid` returns "
                           r"`NO \[UNAVAILABLE\]`.*non-canonical value "
                           r"returns `NO \[SERVERBUG\]`")
    assert_section_matches(errors, "## Dovecot Visible Mapping",
                           r"GUID is not yet materialized makes LIST, "
                           r"SELECT, and STATUS a temporary failure; a "
                           r"corrupt stored GUID is a permanent failure")
    assert_section_matches(api, "## Delivery Ingestion Operation Contract",
                           r"`MailboxIdentityAssigned`")
    assert_section_matches(api, "## Mail Event Stream Operation Contract",
                           r"`MailboxIdentityAssigned` records are not "
                           r"streamed")

    runtime = section_map(read(CONTRACTS / "linux-runtime.md"))
    assert_section_matches(runtime, "## Daemon Restart Behavior",
                           r"adopts mailbox GUIDs")
    assert_section_matches(runtime,
                           "## Delivery Materialization Troubleshooting",
                           r"does not have a recoverable torn suffix.*"
                           r"`unknown-event-type`.*do not truncate it")
    assert_section_matches(runtime, "## Systemd Operational Model",
                           r"Upgrading to a release with daemon-minted "
                           r"mailbox GUIDs")
    assert_section_matches(runtime, "## Systemd Operational Model",
                           r"Mailbox attributes \(IMAP METADATA\).*not "
                           r"carried over")

    backup = section_map(read(CONTRACTS / "backup-restore-workflow.md"))
    assert_section_matches(backup, "## Recovery Decisions",
                           r"`MailboxIdentityAssigned`")


MARKER = ("Specified by ADR 0008",
          "specified by ADR 0008",
          "once ADR 0008 is implemented",
          "implemented by issue #367 follow-ups")

# Every place that carried a marker while ADR 0008 was being implemented.
MARKED_DOCUMENTS = [
    CONTRACTS / "mutation-journal.md",
    CONTRACTS / "core-schema.md",
    CONTRACTS / "mailbox-storage-model.md",
    CONTRACTS / "core-daemon-api.md",
    CONTRACTS / "libchronoid-dependency.md",
    CONTRACTS / "linux-runtime.md",
    CONTRACTS / "backup-restore-workflow.md",
    ADR_0003_PATH,
    ADR_PATH,
]


def normalize(text: str) -> str:
    return re.sub(r"\s+", " ", text)


def check_markers_removed() -> None:
    """ADR 0008 is implemented, so no text may still be marked unimplemented."""
    for path in MARKED_DOCUMENTS:
        body = normalize(read(path))
        for marker in MARKER:
            assert marker not in body, (
                f"{path.name} still carries the ADR 0008 marker: {marker}"
            )


def main() -> None:
    check_adr()
    check_contracts()
    check_markers_removed()


if __name__ == "__main__":
    main()
