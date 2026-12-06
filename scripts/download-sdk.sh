#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")/.."
echo "Switch 2 SDK is installed automatically from the official [ounce] pacman repository"
echo "during 'docker build' (https://pkg.ouncebrew.org: libounce, ouncevk, libkaihen, devkitA64)."
echo "No external SDK tarball download is required."
python3 scripts/check-sdk.py
