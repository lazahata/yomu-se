#!/usr/bin/env python3
"""Gzip src/network/html/file_manager.html into a PROGMEM C++ header.

Runs automatically as a PlatformIO pre-build script (extra_scripts) and can
also be invoked directly with python3.
"""

import gzip
from pathlib import Path

try:
    Import("env")  # type: ignore[name-defined]
    ROOT = Path(env.subst("$PROJECT_DIR"))
except NameError:
    ROOT = Path(__file__).resolve().parent.parent

SRC = ROOT / "src" / "network" / "html" / "file_manager.html"
DST = ROOT / "src" / "network" / "html" / "FileManagerPage.generated.h"


def generate() -> None:
    raw = SRC.read_bytes()
    gz = gzip.compress(raw, compresslevel=9, mtime=0)

    lines = [
        "#pragma once",
        "// Auto-generated from src/network/html/file_manager.html by tools/gen_web_asset.py.",
        "#include <pgmspace.h>",
        "#include <cstddef>",
        "#include <cstdint>",
        "",
        f"inline constexpr size_t kFileManagerPageGzLen = {len(gz)};",
        "inline const uint8_t kFileManagerPageGz[] PROGMEM = {",
    ]
    for i in range(0, len(gz), 16):
        chunk = ", ".join(f"0x{b:02x}" for b in gz[i : i + 16])
        lines.append(f"    {chunk},")
    lines.append("};")
    lines.append("")
    content = "\n".join(lines)

    if DST.exists() and DST.read_text(encoding="utf-8") == content:
        return
    DST.write_text(content, encoding="utf-8")


generate()
