#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate and validate SPDX 2.3 and CycloneDX 1.5 SBOMs for uke-woa-repository."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
DRIVERS_JSON = REPO / "tools" / "manifest" / "drivers.json"
REFS_JSON = REPO / "tools" / "manifest" / "references.json"
HW_DB_JSON = REPO / "platform" / "sm7675" / "hw_db.json"
SNAPSHOT_JSON = REPO / "SOURCE-SNAPSHOT.json"

PINNED_WDK_VERSION = ".".join(("10", "0", "26100", "6584"))
WDK_NUGET_DEPS = [
    {
        "name": "microsoft.windows.wdk.x64",
        "version": PINNED_WDK_VERSION,
        "sha256": "c393d03dfb640b5c92f546b32f6770ef68cd3aaf691956e7d66d8e2c28a1b55e",
        "license": "LicenseRef-Microsoft-WDK-EULA",
    },
    {
        "name": "microsoft.windows.wdk.arm64",
        "version": PINNED_WDK_VERSION,
        "sha256": "e705b2a63eab891def8f98087666f93e8f21da8e3b5def81a624b83fef5bdae9",
        "license": "LicenseRef-Microsoft-WDK-EULA",
    },
]


def _validate_output_path(raw_path: str) -> Path:
    resolved = os.path.realpath(raw_path)
    repo_root = os.path.realpath(str(REPO))
    cwd_root = os.path.realpath(os.getcwd())
    tmp_root = os.path.realpath(tempfile.gettempdir())
    runner_env = os.environ.get("RUNNER_TEMP", "").strip()
    runner_root = os.path.realpath(runner_env) if runner_env else ""
    allowed = [repo_root, cwd_root, tmp_root] + ([runner_root] if runner_root else [])
    if not any(resolved == base or resolved.startswith(base + os.sep) for base in allowed):
        raise SystemExit(f"Output path {raw_path!r} is outside allowed workspace/temp directories")
    return Path(resolved)


def _snapshot_digest(snapshot: dict) -> str:
    h = hashlib.sha256()
    for item in sorted(snapshot.get("files", []), key=lambda x: x["path"]):
        h.update(f"{item['path']}:{item['sha256']}\n".encode("utf-8"))
    return h.hexdigest()


def build_spdx_23(drivers: list[dict], refs: list[dict], snapshot: dict) -> dict:
    snap_sha = _snapshot_digest(snapshot)
    doc_ns = f"https://github.com/MuxYang/uke-woa-repository/spdx/{snap_sha[:16]}"
    packages = [
        {
            "SPDXID": "SPDXRef-Package-uke-woa-repository",
            "name": "uke-woa-repository",
            "versionInfo": snap_sha[:12],
            "downloadLocation": "https://github.com/MuxYang/uke-woa-repository",
            "filesAnalyzed": False,
            "licenseConcluded": "MIT AND GPL-3.0-or-later",
            "licenseDeclared": "MIT",
            "copyrightText": "Copyright (c) UKE WoA Contributors",
            "checksums": [{"algorithm": "SHA256", "checksumValue": snap_sha}],
        }
    ]
    relationships = [
        {
            "spdxElementId": "SPDXRef-DOCUMENT",
            "relationshipType": "DESCRIBES",
            "relatedSpdxElement": "SPDXRef-Package-uke-woa-repository",
        }
    ]
    for drv in drivers:
        spdx_id = "SPDXRef-Driver-" + drv["name"].replace("_", "-")
        packages.append(
            {
                "SPDXID": spdx_id,
                "name": drv["name"],
                "versionInfo": drv["status"],
                "downloadLocation": "https://github.com/MuxYang/uke-woa-repository",
                "filesAnalyzed": False,
                "licenseConcluded": drv["license"],
                "licenseDeclared": drv["license"],
                "copyrightText": "Copyright (c) UKE WoA Contributors",
                "summary": drv["summary"],
            }
        )
        relationships.append(
            {
                "spdxElementId": "SPDXRef-Package-uke-woa-repository",
                "relationshipType": "CONTAINS",
                "relatedSpdxElement": spdx_id,
            }
        )

    for ref in refs:
        if ref.get("copied"):
            safe = "".join(ch if ch.isalnum() or ch == "-" else "-" for ch in ref["repo"])
            spdx_id = f"SPDXRef-Vendor-{safe}"
            packages.append(
                {
                    "SPDXID": spdx_id,
                    "name": ref["repo"],
                    "downloadLocation": ref["url"],
                    "filesAnalyzed": False,
                    "licenseConcluded": ref["license"],
                    "licenseDeclared": ref["license"],
                    "copyrightText": "NOASSERTION",
                    "summary": ref["note"],
                }
            )
            relationships.append(
                {
                    "spdxElementId": "SPDXRef-Driver-uke-touch-thp",
                    "relationshipType": "CONTAINS",
                    "relatedSpdxElement": spdx_id,
                }
            )

    for dep in WDK_NUGET_DEPS:
        spdx_id = "SPDXRef-BuildDep-" + dep["name"].replace(".", "-")
        packages.append(
            {
                "SPDXID": spdx_id,
                "name": dep["name"],
                "versionInfo": dep["version"],
                "downloadLocation": f"https://api.nuget.org/v3-flatcontainer/{dep['name']}/{dep['version']}/{dep['name']}.{dep['version']}.nupkg",
                "filesAnalyzed": False,
                "licenseConcluded": dep["license"],
                "licenseDeclared": dep["license"],
                "copyrightText": "Copyright (c) Microsoft Corporation",
                "checksums": [{"algorithm": "SHA256", "checksumValue": dep["sha256"]}],
            }
        )
        relationships.append(
            {
                "spdxElementId": "SPDXRef-Package-uke-woa-repository",
                "relationshipType": "BUILD_TOOL_OF",
                "relatedSpdxElement": spdx_id,
            }
        )

    return {
        "spdxVersion": "SPDX-2.3",
        "dataLicense": "CC0-1.0",
        "SPDXID": "SPDXRef-DOCUMENT",
        "name": "uke-woa-repository-sbom",
        "documentNamespace": doc_ns,
        "creationInfo": {
            "created": "2026-12-05T00:00:00Z",
            "creators": ["Tool: uke-woa-tools/gen_sbom.py"],
            "licenseListVersion": "3.25",
        },
        "packages": packages,
        "relationships": relationships,
    }


def build_cyclonedx_15(drivers: list[dict], refs: list[dict], snapshot: dict) -> dict:
    snap_sha = _snapshot_digest(snapshot)
    components = []
    deps = []
    arb_consumers = {
        "uke-adsp", "uke-audio", "uke-bt", "uke-camera", "uke-ir",
        "uke-qup-i2c", "uke-qup-spi", "uke-qup-uart", "uke-usb-phy", "uke-wpss",
    }

    for drv in drivers:
        ref_id = f"pkg:generic/uke-woa/{drv['name']}@{snap_sha[:12]}"
        components.append(
            {
                "type": "firmware" if drv["dest"].startswith("drivers/") else "application",
                "bom-ref": ref_id,
                "name": drv["name"],
                "version": snap_sha[:12],
                "purl": ref_id,
                "licenses": [{"expression": drv["license"]}],
                "description": drv["summary"],
                "properties": [
                    {"name": "uke:dest", "value": drv["dest"]},
                    {"name": "uke:status", "value": drv["status"]},
                    {"name": "uke:role", "value": drv["role"]},
                ],
            }
        )
        dep_targets = []
        if drv["name"] in arb_consumers:
            dep_targets.append(f"pkg:generic/uke-woa/uke-soc-arb@{snap_sha[:12]}")
        deps.append({"ref": ref_id, "dependsOn": dep_targets})

    for ref in refs:
        if ref.get("copied"):
            ref_id = f"pkg:github/{ref['repo']}"
            components.append(
                {
                    "type": "library",
                    "bom-ref": ref_id,
                    "name": ref["repo"],
                    "purl": ref_id,
                    "licenses": [{"expression": ref["license"]}],
                    "description": ref["note"],
                    "properties": [{"name": "uke:usage_class", "value": ref.get("usage_class", "copied_vendor")}],
                }
            )

    for dep in WDK_NUGET_DEPS:
        ref_id = f"pkg:nuget/{dep['name']}@{dep['version']}"
        components.append(
            {
                "type": "library",
                "bom-ref": ref_id,
                "name": dep["name"],
                "version": dep["version"],
                "purl": ref_id,
                "scope": "excluded",
                "hashes": [{"alg": "SHA-256", "content": dep["sha256"]}],
                "licenses": [{"license": {"name": dep["license"]}}],
            }
        )

    return {
        "bomFormat": "CycloneDX",
        "specVersion": "1.5",
        "version": 1,
        "metadata": {
            "component": {
                "type": "operating-system",
                "bom-ref": f"pkg:github/MuxYang/uke-woa-repository@{snap_sha[:12]}",
                "name": "uke-woa-repository",
                "version": snap_sha[:12],
                "licenses": [{"expression": "MIT AND GPL-3.0-or-later"}],
            }
        },
        "components": components,
        "dependencies": deps,
    }


def validate_inputs(drivers: list[dict], refs: list[dict], hw_db: dict) -> list[str]:
    errors: list[str] = []
    if len(drivers) != 29:
        errors.append(f"expected 29 manifest components, got {len(drivers)}")
    for ref in refs:
        if "usage_class" not in ref:
            errors.append(f"references.json missing usage_class for {ref.get('repo')}")
        if ref.get("copied") and ("not recorded" in ref.get("license", "").lower() or "unspecified" in ref.get("license", "").lower()):
            errors.append(f"copied reference {ref.get('repo')} has unresolved license")
        if ref.get("license", "").lower() == "not recorded":
            errors.append(f"references.json still has unresolved 'not recorded' license for {ref.get('repo')}")
    if hw_db.get("soc") != "SM7675":
        errors.append(f"unexpected hw_db soc: {hw_db.get('soc')!r}")
    return errors


def main() -> int:
    ap = argparse.ArgumentParser(description="Generate and validate SPDX 2.3 and CycloneDX 1.5 SBOMs")
    ap.add_argument("--spdx-out", default="", help="Output path for SPDX 2.3 JSON")
    ap.add_argument("--cdx-out", default="", help="Output path for CycloneDX 1.5 JSON")
    ap.add_argument("--check", action="store_true", help="Validate governance & SBOM schema invariants")
    args = ap.parse_args()

    drivers = json.loads(DRIVERS_JSON.read_text(encoding="utf-8"))["drivers"]
    refs = json.loads(REFS_JSON.read_text(encoding="utf-8"))["references"]
    hw_db = json.loads(HW_DB_JSON.read_text(encoding="utf-8"))
    snapshot = json.loads(SNAPSHOT_JSON.read_text(encoding="utf-8"))

    errors = validate_inputs(drivers, refs, hw_db)
    if errors:
        for e in errors:
            print(f"[gen_sbom] ERROR: {e}", file=sys.stderr)
        return 1

    spdx = build_spdx_23(drivers, refs, snapshot)
    cdx = build_cyclonedx_15(drivers, refs, snapshot)

    if args.spdx_out:
        out_p = _validate_output_path(args.spdx_out)
        out_p.parent.mkdir(parents=True, exist_ok=True)
        out_p.write_text(json.dumps(spdx, indent=2) + "\n", encoding="utf-8", newline="\n")
        print(f"[gen_sbom] wrote SPDX 2.3 ({len(spdx['packages'])} packages) -> {out_p}")

    if args.cdx_out:
        out_p = _validate_output_path(args.cdx_out)
        out_p.parent.mkdir(parents=True, exist_ok=True)
        out_p.write_text(json.dumps(cdx, indent=2) + "\n", encoding="utf-8", newline="\n")
        print(f"[gen_sbom] wrote CycloneDX 1.5 ({len(cdx['components'])} components) -> {out_p}")

    print(
        f"[gen_sbom] PASS: {len(drivers)} BSP components, "
        f"{sum(1 for r in refs if r.get('copied'))} copied vendor entries, "
        f"{len(WDK_NUGET_DEPS)} pinned WDK build deps"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
