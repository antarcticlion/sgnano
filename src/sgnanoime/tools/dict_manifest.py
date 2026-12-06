#!/usr/bin/env python3
"""Small helpers for third-party dictionary manifests.

The manifest format is documented in docs/modification_log.md.  Importers
should use these helpers so the SHA-256, file sizes and license hashes are
recorded consistently.
"""
from __future__ import annotations

import hashlib
import json
import os
import subprocess
from datetime import date
from typing import Any


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def file_info(path: str, label: str | None = None) -> dict[str, Any]:
    return {
        "path": label or os.path.basename(path),
        "bytes": os.path.getsize(path),
        "sha256": sha256_file(path),
    }


def git_commit() -> str:
    try:
        return subprocess.check_output(
            ["git", "rev-parse", "--short", "HEAD"], text=True,
            stderr=subprocess.DEVNULL).strip()
    except Exception:
        return ""


def base_manifest(source_name: str, version: str, url: str,
                  source_files: list[dict[str, Any]],
                  license_name: str, license_file: str | None,
                  tool_name: str, tool_version: str = "") -> dict[str, Any]:
    lic: dict[str, Any] = {"name": license_name}
    if license_file and os.path.exists(license_file):
        info = file_info(license_file)
        lic.update({"file": license_file, "sha256": info["sha256"],
                    "bytes": info["bytes"]})
    return {
        "schema": 1,
        "date": date.today().isoformat(),
        "source": {
            "name": source_name,
            "version": version,
            "url": url,
            "files": source_files,
        },
        "license": lic,
        "tool": {
            "name": tool_name,
            "version": tool_version,
            "git_commit": git_commit(),
        },
        "transformations": [],
        "output": {},
        "notes": "",
    }


def write_manifest(path: str, manifest: dict[str, Any]) -> None:
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=2, sort_keys=False)
        f.write("\n")
