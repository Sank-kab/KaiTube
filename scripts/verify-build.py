#!/usr/bin/env python3
import json
import re
import struct
import subprocess
from pathlib import Path


def parse_ver(v: str):
    base = v.split("-", 1)[0].lstrip("r")
    return tuple(int(p) for p in re.findall(r"\d+", base))


commands = json.loads(Path("cmake-build-switch2/compile_commands.json").read_text(encoding="utf-8"))
main = next(c for c in commands if c["file"].endswith("/src/main.cpp"))
cmd_str = main.get("command", " ".join(main.get("arguments", [])))
assert "-D__SWITCH2__" in cmd_str, "Missing Switch 2 define (-D__SWITCH2__)"

link_map = Path("cmake-build-switch2/kaitube-native.map").read_text(encoding="utf-8", errors="replace")
assert "/libounce/lib/libounce.a" in link_map, "Static libounce.a was not linked"
assert "/libnx/lib/libnx.a" not in link_map, "Switch 1 libnx was linked"
assert "libmpv" not in link_map, "Dead libmpv library is still referenced in link map"
for lib in ("EGL", "GLESv2", "glapi", "drm_nouveau", "vulkan"):
    forbidden = f"/portlibs/switch/lib/lib{lib}.a"
    assert forbidden not in link_map, f"Switch 1 GPU library referenced: {forbidden}"
for ff in ("libavformat.a", "libavcodec.a", "libavfilter.a", "libswscale.a", "libavutil.a"):
    assert ff in link_map, f"Expected Switch 2 FFmpeg archive not linked: {ff}"
print("Build target checked: __SWITCH2__, static libounce.a, FFmpeg linked; NO libnx, NO Switch 1 GPU libs, NO libmpv.")

cfg = json.loads(Path("sdk/build-sdk.json").read_text(encoding="utf-8"))
out = subprocess.check_output(
    ["dkp-pacman", "-Q", "devkitA64", "libounce", "ouncevk", "libkaihen"],
    text=True,
)
installed = dict(line.split()[:2] for line in out.strip().splitlines() if len(line.split()) >= 2)
for pkg, min_ver in cfg["packages"].items():
    assert pkg in installed, f"Missing installed SDK package: {pkg}"
    assert parse_ver(installed[pkg]) >= parse_ver(min_ver), (
        f"SDK package {pkg} version {installed[pkg]} < expected {min_ver}"
    )
print("Installed [ounce] SDK packages checked:", ", ".join(f"{k}={v}" for k, v in installed.items()))

# Check the actual produced NRO's embedded hbmenu presentation.
cmake_txt = Path("CMakeLists.txt").read_text(encoding="utf-8")
ver_match = re.search(r'^set\(KAITUBE_RELEASE\s+"([^"]+)"\)', cmake_txt, re.M)
assert ver_match, "Could not read KAITUBE_RELEASE from CMakeLists.txt"
expected_ver = ver_match.group(1)

nro = Path("cmake-build-switch2/kaitube.nro").read_bytes()
assert nro[0x10:0x14] == b"NRO0", "Invalid NRO header"
asset = struct.unpack_from("<I", nro, 0x18)[0]
assert nro[asset : asset + 4] == b"ASET", "Missing NRO assets"
icon_offset, icon_size, nacp_offset, nacp_size = struct.unpack_from("<QQQQ", nro, asset + 8)
assert (
    nro[asset + icon_offset : asset + icon_offset + icon_size]
    == Path("resources/icon/icon.jpg").read_bytes()
), "Unexpected hbmenu icon"
nacp = nro[asset + nacp_offset : asset + nacp_offset + nacp_size]


def cstr(data: bytes) -> str:
    return data.split(b"\0", 1)[0].decode("utf-8")


assert cstr(nacp[:512]) == "KaiTube", "Unexpected hbmenu title"
assert cstr(nacp[512:768]) == "Sank-kab", "Unexpected hbmenu author"
assert cstr(nacp[0x3060:0x3070]) == expected_ver, f"Unexpected hbmenu version: {cstr(nacp[0x3060:0x3070])!r} != {expected_ver!r}"
print(f"NRO presentation checked: KaiTube / Sank-kab / {expected_ver} and matching icon.")

# Ensure zero hardcoded Google/YouTube OAuth client secrets or client IDs in the NRO.
for pattern_label, pattern in (
    ("Google OAuth client_secret (GOCSPX-...)", rb"GOCSPX-[A-Za-z0-9_-]{12,}"),
    ("Google OAuth client_id (*.apps.googleusercontent.com)", rb"[0-9]{8,}-[A-Za-z0-9_-]{10,}\.apps\.googleusercontent\.com"),
):
    assert re.search(pattern, nro) is None, f"Forbidden hardcoded {pattern_label} found in NRO"
print("NRO secret hygiene checked: no embedded Google OAuth client IDs/secrets.")
