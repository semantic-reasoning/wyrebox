#!/usr/bin/env python3

import argparse
import re
from pathlib import Path
import shutil
import subprocess


REPO_ROOT = Path(__file__).resolve().parents[2]
SCHEMA_PATH = REPO_ROOT / "wyrebox" / "wyrebox-daemon-api.capnp"
V0_SCHEMA_PATH = (REPO_ROOT / "tests" / "daemon-api" / "fixtures" /
                  "daemon-api-v0.capnp")
CAPNP_OUTPUT_FLAG = "-ocapnp"

REQUIRED_TOP_LEVEL = [
    "struct RequestFrame",
    "struct ResponseFrame",
    "struct RequestIdentity",
    "struct SuccessFrame",
    "struct ErrorFrame",
    "struct StreamChunkFrame",
    "enum ErrorClass",
]

REQUIRED_IDENTITY_FIELDS = [
    "requestId",
    "deliveryId",
    "callerIdentity",
    "toolIdentity",
    "accountIdentity",
    "correlationId",
    "durableMarker",
    "journalOffset",
    "journalSequence",
]

REQUIRED_ERROR_CLASSES = [
    "temporaryFailure",
    "permanentFailure",
    "permissionDenied",
    "notFound",
    "conflict",
    "internalError",
]

REQUIRED_OPERATION_GROUPS = [
    "deliveryIngestion",
    "struct DeliveryIngestionRequest",
    "mailboxList",
    "struct MailboxListRequest",
    "struct MailboxListResponse",
    "struct MailboxListEntry",
    "enum MailboxListEntryKind",
    "enum MailboxListChildState",
    "mailboxSelect",
    "struct MailboxSelectRequest",
    "messageFetch",
    "struct MessageFetchRequest",
    "messageSearch",
    "struct MessageSearchRequest",
    "flagKeywordUpdate",
    "struct FlagKeywordUpdateRequest",
    "factMutation",
    "struct FactMutationRequest",
    "mailEventStream",
    "struct MailEventStreamRequest",
    "wirelogPredicateQuery",
    "struct WirelogPredicateQueryRequest",
    "duckDBQueryTemplate",
    "struct DuckDBQueryTemplateRequest",
]

REQUIRED_MAIL_EVENT_STREAM_REQUEST_FIELDS = [
    "accountIdentity @0 :Text;",
    "afterJournalOffset @1 :UInt64;",
    "afterJournalSequence @2 :UInt64;",
]

REQUIRED_STREAM_FIELDS = [
    "messageId",
    "queryId",
    "chunkIndex",
    "bytes",
    "endOfStream",
]

REQUIRED_MAILBOX_LIST_RESPONSE_FIELDS = [
    "mailboxList @5 :MailboxListResponse;",
    "requestId @0 :Text;",
    "entries @1 :List(MailboxListEntry);",
    "kind @0 :MailboxListEntryKind;",
    "mailboxId @1 :Text;",
    "mailboxName @2 :Text;",
    "hierarchyDelimiter @3 :Text;",
    "specialUse @4 :Text;",
    "selectable @5 :Bool;",
    "childState @6 :MailboxListChildState;",
    "ordinary @0;",
    "virtual @1;",
    "unknown @0;",
    "hasChildren @1;",
    "hasNoChildren @2;",
]

FORBIDDEN_IMPLEMENTATION_TERMS = [
    "daemon implementation",
    "generated C integration",
    "DuckDB execution code",
    "Wirelog integration code",
    "storage implementation",
]


def assert_contains_all(text: str, needles: list[str], label: str) -> None:
    missing = [needle for needle in needles if needle not in text]
    assert not missing, f"missing {label}: " + ", ".join(missing)


def assert_success_frame_fields(text: str) -> None:
    start = text.index("struct SuccessFrame {")
    end = text.index("\n}", start)
    success_frame = text[start:end]

    expected_fields = [
        "requestId @0 :Text;",
        "durableMarker @1 :Text;",
        "journalOffset @2 :UInt64;",
        "summary @3 :Text;",
        "journalSequence @4 :UInt64;",
    ]
    assert_contains_all(success_frame, expected_fields, "success frame fields")


def assert_mailbox_list_response_fields(text: str) -> None:
    response_frame_start = text.index("struct ResponseFrame {")
    response_frame_end = text.index("\n}", response_frame_start)
    response_frame = text[response_frame_start:response_frame_end]

    mailbox_response_start = text.index("struct MailboxListResponse {")
    mailbox_response_end = text.index("\n}", mailbox_response_start)
    mailbox_response = text[mailbox_response_start:mailbox_response_end]

    mailbox_entry_start = text.index("struct MailboxListEntry {")
    mailbox_entry_end = text.index("\n}", mailbox_entry_start)
    mailbox_entry = text[mailbox_entry_start:mailbox_entry_end]

    entry_kind_start = text.index("enum MailboxListEntryKind {")
    entry_kind_end = text.index("\n}", entry_kind_start)
    entry_kind = text[entry_kind_start:entry_kind_end]

    child_state_start = text.index("enum MailboxListChildState {")
    child_state_end = text.index("\n}", child_state_start)
    child_state = text[child_state_start:child_state_end]

    assert_contains_all(
        response_frame,
        ["mailboxList @5 :MailboxListResponse;"],
        "mailbox LIST response union field",
    )
    assert_contains_all(
        mailbox_response,
        ["requestId @0 :Text;", "entries @1 :List(MailboxListEntry);"],
        "mailbox LIST response fields",
    )
    assert_contains_all(
        mailbox_entry,
        [
            "kind @0 :MailboxListEntryKind;",
            "mailboxId @1 :Text;",
            "mailboxName @2 :Text;",
            "hierarchyDelimiter @3 :Text;",
            "specialUse @4 :Text;",
            "selectable @5 :Bool;",
            "childState @6 :MailboxListChildState;",
            "mailboxGuid @7 :Text;",
        ],
        "mailbox LIST entry fields",
    )

    select_response_start = text.index("struct MailboxSelectResponse {")
    select_response_end = text.index("\n}", select_response_start)
    assert_contains_all(
        text[select_response_start:select_response_end],
        [
            "requestId @0 :Text;",
            "kind @1 :MailboxListEntryKind;",
            "mailboxId @2 :Text;",
            "mailboxName @3 :Text;",
            "uidValidity @4 :UInt32;",
            "uidNext @5 :UInt32;",
            "messageCount @6 :UInt32;",
            "mailboxGuid @7 :Text;",
        ],
        "mailbox SELECT response fields",
    )
    assert_contains_all(
        entry_kind,
        ["ordinary @0;", "virtual @1;"],
        "mailbox LIST entry kinds",
    )
    assert_contains_all(
        child_state,
        ["unknown @0;", "hasChildren @1;", "hasNoChildren @2;"],
        "mailbox LIST child states",
    )


def assert_mail_event_stream_request_fields(text: str) -> None:
    stream_request_start = text.index("struct MailEventStreamRequest {")
    stream_request_end = text.index("\n}", stream_request_start)
    stream_request = text[stream_request_start:stream_request_end]

    assert_contains_all(
        stream_request,
        REQUIRED_MAIL_EVENT_STREAM_REQUEST_FIELDS,
        "mail event stream request fields",
    )


def assert_v0_fixture_predates_mailbox_guid() -> None:
    """The old-reader tests prove nothing once the frozen copy is synced."""
    text = V0_SCHEMA_PATH.read_text(encoding="utf-8")
    assert not re.search(r"^\s*mailboxGuid @", text, re.MULTILINE), (
        "daemon-api-v0.capnp must stay frozen"
    )
    for struct, last in (("MailboxListEntry",
                          "childState @6 :MailboxListChildState;"),
                         ("MailboxSelectResponse",
                          "messageCount @6 :UInt32;")):
        start = text.index(f"struct {struct} {{")
        body = text[start:text.index("\n}", start)]
        assert body.rstrip().endswith(last), (
            f"daemon-api-v0.capnp {struct} must end at its @6 field"
        )


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--capnp-mode",
        choices=("auto", "validate", "skip"),
        default="auto",
        help=(
            "schema compiler validation policy; Meson passes validate or skip, "
            "auto is for direct script execution"
        ),
    )
    parser.add_argument(
        "--capnp-path",
        help="path to capnp when --capnp-mode=validate",
    )
    return parser.parse_args()


def capnp_compile_command(capnp: str) -> list[str]:
    command = [
        capnp,
        "compile",
        CAPNP_OUTPUT_FLAG,
        str(SCHEMA_PATH.relative_to(REPO_ROOT)),
    ]
    assert "-o-" not in command, "capnp validation must not use the null output flag"
    return command


def resolve_capnp_path(args: argparse.Namespace) -> str | None:
    if args.capnp_mode == "skip":
        print("capnp mode skip; skipping schema compiler syntax validation")
        return None

    if args.capnp_mode == "validate":
        assert args.capnp_path, "--capnp-mode=validate requires --capnp-path"
        return args.capnp_path

    capnp = shutil.which("capnp")
    if capnp is None:
        print(
            "capnp mode auto; capnp not found; "
            "skipping schema compiler syntax validation"
        )
        return None

    print(f"capnp mode auto; validating schema with {capnp}")
    return capnp


def run_capnp_syntax_check(capnp: str) -> None:
    command = capnp_compile_command(capnp)

    result = subprocess.run(
        command,
        cwd=REPO_ROOT,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    assert result.returncode == 0, (
        "capnp schema syntax validation failed\n"
        f"stdout:\n{result.stdout}\n"
        f"stderr:\n{result.stderr}"
    )


def main() -> None:
    args = parse_args()

    assert SCHEMA_PATH.is_file(), f"missing schema: {SCHEMA_PATH}"

    text = SCHEMA_PATH.read_text(encoding="utf-8")

    assert_contains_all(text, REQUIRED_TOP_LEVEL, "top-level schema types")
    assert_contains_all(text, REQUIRED_IDENTITY_FIELDS, "identity and durability fields")
    assert_success_frame_fields(text)
    assert_contains_all(text, REQUIRED_ERROR_CLASSES, "error classes")
    assert_contains_all(text, REQUIRED_OPERATION_GROUPS, "operation groups")
    assert_contains_all(text, REQUIRED_STREAM_FIELDS, "stream/chunk fields")
    assert_mailbox_list_response_fields(text)
    assert_mail_event_stream_request_fields(text)
    assert_v0_fixture_predates_mailbox_guid()

    forbidden = [term for term in FORBIDDEN_IMPLEMENTATION_TERMS if term in text]
    assert not forbidden, "schema contains forbidden terms: " + ", ".join(forbidden)

    assert "-o-" not in capnp_compile_command("capnp")

    capnp = resolve_capnp_path(args)
    if capnp is not None:
        run_capnp_syntax_check(capnp)


if __name__ == "__main__":
    main()
