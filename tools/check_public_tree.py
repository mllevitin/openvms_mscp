# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.

"""Check public files and Git metadata before publication."""

import re
import subprocess
import sys
from pathlib import Path


ROOT_FILES = {
    ".dockerignore", ".gitignore", "CMakeLists.txt", "Dockerfile",
    "LICENSE", "NOTICE", "README.md",
    "compose.powerpc.yaml", "compose.x64.yaml",
}
ROOT_DIRS = {
    ".githooks", "cmake", "configs", "docs", "include", "packaging", "src",
    "tests", "third_party", "tools",
}
SENSITIVE_DIRS = {
    ".aws", ".codex", ".git", "captures", "evidence", "input", "secrets",
    "state", "work",
}
BLOCKED_SUFFIX = re.compile(
    r"\.(?:pcap(?:ng)?|img|raw|iso|qcow2?|bin|key|pem|p12|secret|"
    r"list|lis|lst|log|com|patch|tar|gz|tgz|zip|xz|7z|rar)$", re.I
)
RULES = {
    "private IPv4 address": re.compile(
        r"(?<![\d.])(?:10(?:\.\d{1,3}){3}|"
        r"172\.(?:1[6-9]|2\d|3[01])(?:\.\d{1,3}){2}|"
        r"192\.168(?:\.\d{1,3}){2})(?![\d.])"
    ),
    "private absolute path": re.compile(r"/(?:root|home|Users)/[^\s\"']+"),
    "private key or token": re.compile(
        r"-----BEGIN (?:[A-Z0-9]+ )?PRIVATE KEY-----|"
        r"github_pat_[A-Za-z0-9_]{20,}|gh[pousr]_[A-Za-z0-9]{24,}|"
        r"(?:AKIA|ASIA)[A-Z0-9]{16}\b|"
        r"https?://[^\s:@/]+:[^\s@/]+@", re.I
    ),
    "explicit credential assignment": re.compile(
        r"(?im)^[ \t]*(?:export[ \t]+)?[\"']?"
        r"(?:cluster[-_ ]?password|password|passwd|secret|token|api[_-]?key)"
        r"[\"']?[ \t]*(?::[ \t]*[\"']?[^\s\"'\x60#<\[$]|"
        r"=[ \t]*(?:[\"'][^\"'\r\n$]+|\d{3,}\b))"
    ),
    "private research material": re.compile(
        r"(?i)\b(?:(?:openvms|vms)(?:[ \t]+[\w.-]+){0,3}[ \t]+listings?|"
        r"listings?[ \t]+(?:from|of)[ \t]+(?:openvms|vms)|"
        r"\u043b\u0438\u0441\u0442\u0438\u043d\u0433[\u0430-\u044f\u0451]*|"
        r"\u043a\u043e\u043d\u0444\u0438\u0433\u0443\u0440\u0430\u0446\u0438"
        r"[\u0430-\u044f\u0451]*[ \t]+\u0441\u0442\u0435\u043d\u0434\u0430)\b"
    ),
}


def git(*args):
    return subprocess.check_output(["git", *args])


def local_terms():
    policy = Path(git("rev-parse", "--git-path", "info/mscpd-public-deny")
                  .decode().strip())
    if not policy.is_file():
        return ()
    return tuple(line.casefold() for raw in policy.read_text().splitlines()
                 if (line := raw.strip()) and not line.startswith("#"))


def check_text(data, describe, terms):
    if b"\x00" in data or len(data) > 1024 * 1024:
        raise ValueError(f"{describe}: binary data or size exceeds 1 MiB")
    body = data.decode("utf-8")
    for rule, pattern in RULES.items():
        if pattern.search(body):
            raise ValueError(f"{describe}: {rule}")
    folded = body.casefold()
    if any(term in folded for term in terms):
        raise ValueError(f"{describe}: matches a local publication rule")


def check_files(entries, visited, terms):
    for mode, oid, path in entries:
        key = (mode, oid, path)
        if key in visited:
            continue
        parts = path.decode("utf-8").split("/")
        label = f"file {parts[-1]}"
        if (mode not in (b"100644", b"100755")
                or (len(parts) == 1 and parts[0] not in ROOT_FILES)
                or (len(parts) > 1 and parts[0] not in ROOT_DIRS)
                or any(part.casefold() in SENSITIVE_DIRS for part in parts)
                or any(part.casefold().startswith(".env") for part in parts)
                or BLOCKED_SUFFIX.search(parts[-1])
                or (parts[-1].lower().endswith(".hex")
                    and not parts[-1].startswith("synthetic-"))):
            raise ValueError(f"{label}: file type or path is outside the public source set")
        check_text(path, "file name", terms)
        check_text(git("cat-file", "blob", oid.decode("ascii")), label, terms)
        visited.add(key)


def staged_entries():
    for row in git("ls-files", "--stage", "-z").split(b"\0"):
        if row:
            meta, path = row.split(b"\t", 1)
            mode, oid, stage = meta.split()
            if stage != b"0":
                raise ValueError("the index contains an unresolved conflict")
            yield mode, oid, path


def commit_entries(commit):
    for row in git("ls-tree", "-rz", "--full-tree", commit).split(b"\0"):
        if row:
            meta, path = row.split(b"\t", 1)
            mode, _, oid = meta.split()
            yield mode, oid, path


def check_push(terms):
    tips = set()
    for line in sys.stdin:
        branch, oid, remote_branch, _ = line.split()
        if not re.fullmatch(r"(?:[0-9a-f]{40}|[0-9a-f]{64})", oid):
            raise ValueError("invalid object ID in pre-push input")
        if set(oid) != {"0"}:
            check_text(f"{branch}\n{remote_branch}".encode(), "branch name", terms)
            while git("cat-file", "-t", oid).strip() == b"tag":
                tag = git("cat-file", "tag", oid)
                check_text(tag, "tag annotation", terms)
                oid = tag.splitlines()[0].split()[1].decode("ascii")
            if git("cat-file", "-t", oid).strip() != b"commit":
                raise ValueError("the object being pushed must point to a commit")
            tips.add(oid)
    visited = set()
    for commit in git("rev-list", *sorted(tips)).decode().split() if tips else ():
        check_text(git("show", "-s", "--no-show-signature", "--no-notes",
                       "--format=%an%n%ae%n%cn%n%ce%n%B", commit),
                   "commit metadata", terms)
        check_files(commit_entries(commit), visited, terms)


def main():
    try:
        terms = local_terms()
        if sys.argv[1:] == ["staged"]:
            check_files(staged_entries(), set(), terms)
        elif len(sys.argv) == 3 and sys.argv[1] == "message":
            check_text(Path(sys.argv[2]).read_bytes(), "commit message", terms)
        elif sys.argv[1:] == ["push"]:
            check_push(terms)
        else:
            raise ValueError("usage: check_public_tree.py staged|message FILE|push")
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"Public repository check: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
