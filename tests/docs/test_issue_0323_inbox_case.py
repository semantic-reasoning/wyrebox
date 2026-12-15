#!/usr/bin/env python3

from pathlib import Path
import re


REPO_ROOT = Path(__file__).resolve().parents[2]
CONTRACTS = REPO_ROOT / "docs" / "contracts"


def section(text: str, heading: str) -> str:
    match = re.search(rf"^{re.escape(heading)}$(.*?)(?=^## |\Z)", text,
                      flags=re.MULTILINE | re.DOTALL)
    assert match is not None, f"missing section: {heading}"
    return match.group(1)


def assert_matches(text: str, pattern: str, where: str) -> None:
    flexible_pattern = pattern.replace(" ", r"\s+")
    assert re.search(flexible_pattern, text, re.IGNORECASE | re.DOTALL), (
        f"{where} missing contract pattern: {pattern}"
    )


def main() -> None:
    api = (CONTRACTS / "core-daemon-api.md").read_text(encoding="utf-8")
    delivery = section(api, "## Delivery Ingestion Operation Contract")
    assert_matches(delivery,
                   r"the row named exactly `INBOX` if there is one, "
                   r"otherwise the single row whose name equals `INBOX` "
                   r"ignoring ASCII case, which is reused under its stored "
                   r"name and id", "delivery contract")
    assert_matches(delivery,
                   r"several such rows and no exact `INBOX` row make the "
                   r"INBOX ambiguous .*: materialization holds the account, "
                   r"startup skips its INBOX identity with a warning, "
                   r"deliveries to the account fail temporarily before they "
                   r"are journaled unless its `inbox:<account>` id already "
                   r"has a mailbox identity, and APPENDs to that fallback id "
                   r"always fail temporarily",
                   "delivery contract")
    assert_matches(delivery,
                   r"Delivery does not consider visibility: a hidden or "
                   r"unselectable INBOX row is still the INBOX",
                   "delivery contract")

    select = section(api, "## Mailbox List Select Operation Contract")
    assert_matches(select,
                   r"SELECT and STATUS by a name equal to `INBOX` ignoring "
                   r"ASCII case open the account INBOX by the same rule",
                   "mailbox select contract")
    assert_matches(select,
                   r"LIST returns stored names unchanged", "mailbox list "
                   "contract")

    adr = (REPO_ROOT / "docs" / "adr" /
           "0008-daemon-minted-mailbox-guid.md").read_text(encoding="utf-8")
    assert_matches(adr,
                   r"The INBOX of an account whose catalog cannot resolve "
                   r"it, such as several rows whose names differ from "
                   r"`INBOX` only in case \(#323\), is skipped with a "
                   r"warning", "ADR 0008")

    runtime = (CONTRACTS / "linux-runtime.md").read_text(encoding="utf-8")
    runbook = section(runtime, "## Delivery Materialization Troubleshooting")
    assert_matches(runbook,
                   r"several INBOX rows whose names differ only in case",
                   "materialization runbook")
    assert_matches(runbook,
                   r"rename all but one.*keeps its mailbox id, UIDs and "
                   r"GUID", "materialization runbook")
    assert_matches(runbook,
                   r"every delivery to the account is deferred",
                   "materialization runbook")
    assert_matches(runbook,
                   r"`wyreboxd` still starts, logging `mailbox identity "
                   r"adoption skipped the INBOX of account <account>: "
                   r"<error>`", "materialization runbook")
    assert_matches(runbook,
                   r"A case variant next to a row named exactly `INBOX` "
                   r"does not hold the account, but IMAP shows only the "
                   r"`INBOX` row", "materialization runbook")
    assert_matches(runbook,
                   r"rows added directly to the catalog are not journaled",
                   "materialization runbook")


if __name__ == "__main__":
    main()
