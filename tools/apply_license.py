#!/usr/bin/env python3
"""Apply the repository license to generated sources.

Run only after verify_repo.py and the representative driver builds pass.
- Writes root LICENSE from LICENSES/MIT.txt.
- Adds SPDX MIT headers to the 24 MIT drivers.
- Adds SPDX GPL-3.0-or-later headers to the local GPL wrapper files.
- Never changes third-party vendor files or patch contents.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path

SCRIPT = Path(__file__).resolve()
REPO = SCRIPT.parents[1]
MIT_ID = "SPDX-License-Identifier: MIT"
GPL3_ID = "SPDX-License-Identifier: GPL-3.0-or-later"

CODE_SUFFIX = {".c", ".h", ".cpp", ".hpp"}
ASM_SUFFIX = {".asm"}
SCRIPT_SUFFIX = {".py", ".ps1"}
INF_SUFFIX = {".inf"}


def header_for(path: Path) -> str | None:
    if path.suffix.lower() in CODE_SUFFIX:
        return f"// {MIT_ID}"
    if path.suffix.lower() in ASM_SUFFIX:
        return f"; {MIT_ID}"
    if path.suffix.lower() in SCRIPT_SUFFIX:
        return f"# {MIT_ID}"
    if path.suffix.lower() in INF_SUFFIX:
        return f"; {MIT_ID}"
    return None


def add_spdx(path: Path, marker: str, header: str | None = None) -> bool:
    if header is None:
        header = f"# {marker}" if path.suffix.lower() in SCRIPT_SUFFIX else f"// {marker}"
    text = path.read_text(encoding="utf-8", errors="replace")
    if marker in text:
        return False
    # Keep a shebang first.
    lines = text.splitlines(keepends=True)
    if lines and lines[0].startswith("#!"):
        new = lines[0] + header + "\n" + "".join(lines[1:])
    else:
        new = header + "\n" + text
    path.write_text(new, encoding="utf-8", newline="\n")
    return True


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo-root", default=str(REPO))
    args = ap.parse_args()
    repo = Path(args.repo_root).resolve()

    manifest = json.loads((repo / "tools" / "manifest" / "drivers.json").read_text(encoding="utf-8"))
    mit = (repo / "LICENSES" / "MIT.txt").read_text(encoding="utf-8")
    (repo / "LICENSE").write_text(mit, encoding="utf-8", newline="\n")
    print("wrote LICENSE (MIT)")

    added = 0
    for driver in manifest["drivers"]:
        root = repo / driver["dest"]
        if driver["license"] == "MIT":
            for p in sorted(root.rglob("*")):
                if not p.is_file():
                    continue
                header = header_for(p)
                if header and add_spdx(p, MIT_ID, header):
                    added += 1
                    print("MIT ", p.relative_to(repo))
        else:
            # GPL component: only local wrapper/tooling files; vendor and patches untouched.
            for rel in ("uke_thp_replay.cpp", "build.py", "verify_offline.py"):
                p = root / rel
                if p.is_file() and add_spdx(p, GPL3_ID):
                    added += 1
                    print("GPL3", p.relative_to(repo))

    print(f"added {added} SPDX headers")

    # Refresh the snapshot so verify_repo --license-ready sees the final bytes.
    snap_path = repo / "SOURCE-SNAPSHOT.json"
    if snap_path.is_file():
        snap = json.loads(snap_path.read_text(encoding="utf-8"))
        known = {f["path"]: f for f in snap.get("files", [])}
        files = []
        for p in sorted(repo.rglob("*")):
            if not p.is_file():
                continue
            rel = p.relative_to(repo).as_posix()
            if rel.startswith(".git/") or rel == "SOURCE-SNAPSHOT.json":
                continue
            data = p.read_bytes()
            entry = known.get(rel, {"path": rel, "source": "generated"})
            entry["bytes"] = len(data)
            entry["sha256"] = hashlib.sha256(data).hexdigest()
            files.append(entry)
        snap["files"] = files
        snap["file_count"] = len(files)
        snap_path.write_text(json.dumps(snap, indent=2, ensure_ascii=False), encoding="utf-8", newline="\n")
        print(f"refreshed SOURCE-SNAPSHOT.json ({len(files)} files)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
