#!/usr/bin/env python3
import json
import re
import shutil
import subprocess
from pathlib import Path


def parse_ver(v: str):
    # Strip pacman pkgrel (-1, -2, ...) and leading 'r' (e.g. r30)
    base = v.split("-", 1)[0].lstrip("r")
    return tuple(int(p) for p in re.findall(r"\d+", base))


root = Path(__file__).resolve().parents[1]
cfg = json.loads((root / "sdk/build-sdk.json").read_text(encoding="utf-8"))

assert cfg.get("distribution") == "pacman", "sdk/build-sdk.json must specify pacman distribution"
assert cfg.get("repo_url") == "https://pkg.ouncebrew.org", "Unexpected [ounce] repo_url"
assert len(cfg.get("signing_key", "")) == 40, "Invalid [ounce] signing_key fingerprint"
packages = cfg.get("packages", {})
for pkg in ("devkitA64", "libounce", "ouncevk", "libkaihen"):
    assert pkg in packages, f"Missing package requirement in sdk/build-sdk.json: {pkg}"

switch2_cmake = Path("/opt/devkitpro/libounce/cmake/Switch2.cmake")
if switch2_cmake.exists() and shutil.which("dkp-pacman"):
    out = subprocess.check_output(
        ["dkp-pacman", "-Q", "devkitA64", "libounce", "ouncevk", "libkaihen"],
        text=True,
    )
    installed = {}
    for line in out.strip().splitlines():
        parts = line.split()
        if len(parts) >= 2:
            installed[parts[0]] = parts[1]
    for pkg, min_ver in packages.items():
        if pkg not in installed:
            raise SystemExit(f"Missing Switch 2 SDK package: {pkg}")
        if parse_ver(installed[pkg]) < parse_ver(min_ver):
            raise SystemExit(
                f"Switch 2 SDK package {pkg} is {installed[pkg]}, need >= {min_ver}"
            )
    assert Path("/opt/devkitpro/switch2vars.sh").exists(), "Missing /opt/devkitpro/switch2vars.sh"
    assert Path("/opt/devkitpro/devkitA64/bin/aarch64-none-elf-gcc").exists(), "Missing aarch64-none-elf-gcc"
    print("Switch 2 [ounce] SDK verified:", ", ".join(f"{k}={installed[k]}" for k in packages))
else:
    print(
        "SDK config verified ([ounce] pacman repo):",
        cfg["repo_url"],
        ", ".join(f"{k}>={v}" for k, v in packages.items()),
    )
