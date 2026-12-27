#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verify the public repository tree before commit.

Checks structure, required touch components, exclusions, internal strings,
file sizes, and (with --license-ready) the license headers.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
from pathlib import Path

SCRIPT = Path(__file__).resolve()
REPO = SCRIPT.parents[1]

FORBIDDEN_DIRS = {"firmware", "out", "build", "__pycache__", "research"}
FORBIDDEN_SUFFIX = {
    ".sys", ".cat", ".pdb", ".obj", ".img", ".iso", ".vhdx", ".vhd",
    ".wim", ".dll", ".exe", ".bin", ".mdt", ".mbn", ".tlv", ".elf",
    ".efi", ".log", ".tgz", ".zip", ".lib", ".exp", ".ilk", ".pch",
}
FORBIDDEN_TEXT = [
    (re.compile(r"192\.168\.\d+\.\d+"), "private IPv4"),
    (re.compile(r"C:\\+Users\\+", re.I), "user profile path"),
    (re.compile(r"C:\\+UKE-PROVISION", re.I), "provisioning path"),
    (re.compile(r"E:\\+!PROJECT", re.I), "project absolute path"),
    (re.compile(r"E:\\+PadRom", re.I), "ROM absolute path"),
    (re.compile(r"D:\\+Tools", re.I), "toolchain absolute path"),
    (re.compile(r"password\s*=\s*['\"]123456", re.I), "documented VM password"),
    (re.compile(r"UkePadHub|UkeAutoRotate", re.I), "Pad Hub"),
]
TOOL_FILES = {"tools/verify_repo.py", "tools/sync_from_woa.py", "tools/apply_license.py"}


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo-root", default=str(REPO))
    ap.add_argument("--license-ready", action="store_true")
    args = ap.parse_args()
    repo = Path(args.repo_root).resolve()
    problems: list[str] = []

    manifest = json.loads((repo / "tools" / "manifest" / "drivers.json").read_text(encoding="utf-8"))
    drivers = manifest["drivers"]
    mit = [d for d in drivers if d["license"] == "MIT"]
    gpl = [d for d in drivers if d["license"] != "MIT"]

    if len(mit) != 28:
        problems.append(f"expected 28 MIT drivers, found {len(mit)}")
    if len(gpl) != 1 or gpl[0]["name"] != "uke-touch-thp":
        problems.append(f"expected one GPL component uke-touch-thp, found {[d['name'] for d in gpl]}")

    for d in drivers:
        root = repo / d["dest"]
        if not root.is_dir():
            problems.append(f"missing driver directory: {d['dest']}")
            continue
        if d["name"] != "uke-soc-arb" and not (root / "README.md").is_file():
            problems.append(f"missing README: {d['dest']}")

    # Touch components are mandatory.
    if not (repo / "drivers" / "uke-touch-hid").is_dir():
        problems.append("missing drivers/uke-touch-hid")
    thp = repo / "gpl" / "uke-touch-thp"
    required_thp = [
        "COPYING.GPL-3.0", "NOTICE.md", "vendor/LICENSE.Apache-2.0",
        "vendor/touch-thp-packet.hpp", "uke_thp_replay.cpp",
    ]
    for rel in required_thp:
        if not (thp / rel).is_file():
            problems.append(f"missing touch-thp file: {rel}")
    patches = sorted((thp / "patches").glob("*.patch")) if (thp / "patches").is_dir() else []
    if len(patches) != 4:
        problems.append(f"expected 4 touch-thp patches, found {len(patches)}")
    notice = (thp / "NOTICE.md").read_text(encoding="utf-8", errors="replace") if (thp / "NOTICE.md").is_file() else ""
    for token in ("GPL-2.0-or-later", "34046210932d654a4c0df0121ecc31c008f8148c", "5e583fe91832e0079e7cd4dbe4dfc684a62902b1"):
        if token not in notice:
            problems.append(f"touch-thp NOTICE missing {token}")
    packet = (thp / "vendor" / "touch-thp-packet.hpp").read_text(encoding="utf-8", errors="replace") if (thp / "vendor" / "touch-thp-packet.hpp").is_file() else ""
    if "GPL-2.0-or-later" not in packet:
        problems.append("touch-thp-packet.hpp missing GPL-2.0-or-later")

    # Excluded drivers must not be present.
    for name in ("uke-display",):
        if (repo / "drivers" / name).exists() or (repo / "gpl" / name).exists():
            problems.append(f"excluded driver present: {name}")

    # Filesystem checks.
    snapshot_path = repo / "SOURCE-SNAPSHOT.json"
    snapshot = {}
    if not snapshot_path.is_file():
        problems.append("missing SOURCE-SNAPSHOT.json")
    else:
        snapshot = json.loads(snapshot_path.read_text(encoding="utf-8"))

    seen = set()
    for p in sorted(repo.rglob("*")):
        if not p.is_file():
            continue
        rel = p.relative_to(repo).as_posix()
        if rel == ".git" or rel.startswith(".git/"):
            continue
        seen.add(rel)
        parts = set(rel.lower().split("/"))
        for bad in FORBIDDEN_DIRS:
            if bad in parts:
                problems.append(f"forbidden directory: {rel}")
        if p.suffix.lower() in FORBIDDEN_SUFFIX:
            problems.append(f"forbidden file type: {rel}")
        if p.stat().st_size > 1_048_576:
            problems.append(f"file > 1 MiB: {rel} ({p.stat().st_size})")
        if p.suffix.lower() in {".md", ".txt", ".c", ".h", ".cpp", ".hpp", ".py", ".ps1", ".inf", ".asm", ".json", ".patch"} and rel not in TOOL_FILES:
            text = p.read_text(encoding="utf-8", errors="replace")
            for rx, label in FORBIDDEN_TEXT:
                if rx.search(text):
                    problems.append(f"forbidden {label}: {rel}")

    # Snapshot integrity.
    if snapshot:
        recorded = {f["path"]: f for f in snapshot.get("files", [])}
        for rel in sorted(seen):
            if rel == "SOURCE-SNAPSHOT.json":
                continue
            if rel not in recorded:
                problems.append(f"not in SOURCE-SNAPSHOT: {rel}")
            elif sha256(repo / rel) != recorded[rel]["sha256"]:
                problems.append(f"snapshot hash mismatch: {rel}")
        for rel in recorded:
            if rel not in seen:
                problems.append(f"snapshot file missing on disk: {rel}")

    # License readiness.
    if args.license_ready:
        lic = repo / "LICENSE"
        if not lic.is_file():
            problems.append("missing LICENSE")
        else:
            lt = lic.read_text(encoding="utf-8", errors="replace")
            if "MIT License" not in lt or "Permission is hereby granted" not in lt:
                problems.append("LICENSE is not MIT")
        code_suffix = {".c", ".h", ".cpp", ".hpp", ".asm", ".inf", ".py", ".ps1"}
        for d in mit:
            root = repo / d["dest"]
            if not root.is_dir():
                continue
            for p in root.rglob("*"):
                if p.is_file() and p.suffix.lower() in code_suffix:
                    if "SPDX-License-Identifier: MIT" not in p.read_text(encoding="utf-8", errors="replace"):
                        problems.append(f"missing MIT SPDX: {p.relative_to(repo)}")
        for p in sorted((repo / "tools").rglob("*.py")):
            if p.is_file() and "SPDX-License-Identifier: MIT" not in p.read_text(encoding="utf-8", errors="replace"):
                problems.append(f"missing MIT SPDX: {p.relative_to(repo)}")
        common_root = repo / "drivers" / "common"
        if common_root.is_dir():
            for p in sorted(common_root.rglob("*")):
                if p.is_file() and p.suffix.lower() in code_suffix:
                    if "SPDX-License-Identifier: MIT" not in p.read_text(encoding="utf-8", errors="replace"):
                        problems.append(f"missing MIT SPDX: {p.relative_to(repo)}")
        wrapper = thp / "uke_thp_replay.cpp"
        if wrapper.is_file() and "SPDX-License-Identifier: GPL-3.0-or-later" not in wrapper.read_text(encoding="utf-8", errors="replace"):
            problems.append("touch-thp wrapper missing GPL-3.0-or-later SPDX")
        for p in thp.rglob("*"):
            if p.is_file() and p.suffix.lower() in code_suffix:
                if "SPDX-License-Identifier: MIT" in p.read_text(encoding="utf-8", errors="replace"):
                    problems.append(f"MIT SPDX inside GPL tree: {p.relative_to(repo)}")

    # INF-vs-manifest Device ID cross-check.
    dev_id_rx = re.compile(r"\b(?:ACPI|UKE|ROOT)\\[A-Za-z0-9_]+\b")
    for d in mit:
        root = repo / d["dest"]
        infs = sorted(root.rglob("*.inf"))
        if not infs:
            continue
        inf_ids: set[str] = set()
        for inf in infs:
            for line in inf.read_text(encoding="utf-8", errors="replace").splitlines():
                stripped = line.split(";", 1)[0]
                if "=" in stripped and "," in stripped:
                    for m in dev_id_rx.findall(stripped):
                        inf_ids.add(m.upper())
        manifest_ids = {x.upper() for x in d.get("devices", [])}
        if inf_ids != manifest_ids:
            problems.append(
                f"INF-vs-manifest Device ID drift in {d['name']}: inf={sorted(inf_ids)} manifest={sorted(manifest_ids)}"
            )

    if problems:
        print("\n".join(f"FAIL {p}" for p in problems))
        print(f"VERIFY FAILED: {len(problems)} problem(s)")
        return 1
    print(f"VERIFY OK: {len(seen)} files, {len(mit)} MIT drivers, {len(gpl)} GPL component")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
