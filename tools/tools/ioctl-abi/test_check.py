# -
# Copyright (c) 2026 Ky Nguyen
#
# SPDX-License-Identifier: BSD-2-Clause

"""Regression tests for the ioctl checker."""

import json
import os
import subprocess
import sys
from pathlib import Path

import pytest

import check

SRCTOP = Path(os.getenv("SRCTOP")) or Path(__file__).resolve().parents[3]
MFI = "sys/dev/mfi/mfi_ioctl.h"


def run_check(*args: list[str]) -> str:
    """Run check.py from the source root."""
    return subprocess.check_output(
        [sys.executable, check.__file__, *args], cwd=SRCTOP, text=True
    )


def test_definitions() -> None:
    source = r"""// Ignore this command \
#define HIDDEN _IOW('T', 1, int)
#define NEXT \
    _IOR('T', 2, int)
#define NEWLINE _IOW('\n', 3, int)
"""
    assert check.definitions(source) == {"NEXT": 3, "NEWLINE": 5}


def test_cycle() -> None:
    nodes = {
        "1": "!DIDerivedType(tag: DW_TAG_pointer_type, baseType: !2)",
        "2": "!DIDerivedType(tag: DW_TAG_typedef, baseType: !2)",
    }
    with pytest.raises(ValueError, match="cycle"):
        check.payload_details(nodes, "!DIGlobalVariable(type: !1)")


def test_missing_metadata() -> None:
    layouts, errors = check.parse_probes("", ["TEST"])
    assert not layouts
    assert "TEST" in errors


def test_mfi() -> None:
    args = ("--header", MFI, "--command", "MFIIO_PASSTHRU")
    report = run_check(*args)
    assert "amd64, aarch64: 0xc0444366, 68 bytes" in report
    assert "i386, armv7: 0xc0404366, 64 bytes" in report
    assert report.count("$.buf") == 1
    assert "alignment" not in report
    assert "alignment 1" in run_check(*args, "--verbose")


@pytest.mark.parametrize("name", ["MFIIO_PASSTHRU", "MFIIO_PASSTHRU32"])
def test_compat32(name: str) -> None:
    report = run_check("--compat32", "--header", MFI, "--command", name)
    assert "amd64 vs i386: matches, 0xc0404366, 64 bytes" in report
    assert "aarch64 vs armv7: matches, 0xc0404366, 64 bytes" in report


def test_padding(tmp_path: Path) -> None:
    header = tmp_path / "pad.h"
    header.write_text("""
struct pad { uint32_t a; uint64_t b; };
#define PAD _IOW('T', 1, struct pad)
#ifdef COMPAT_FREEBSD32
#define PAD32 _IOW('T', 1, struct pad)
#endif
""")
    report = run_check("--header", str(header), "--compat32")
    assert "amd64 vs i386: differs" in report
    assert "aarch64 vs armv7: matches" in report


def test_nested_pointer(tmp_path: Path) -> None:
    header = tmp_path / "nested.h"
    header.write_text("""
union arg {
    _Alignas(8) char pad[16];
    struct { void *ptr[2]; } data;
};
#define NESTED _IOW('T', 1, union arg)
#define BAD _IOW('T', 2, struct incomplete)
""")
    good, bad = json.loads(run_check("--header", str(header), "--json"))
    assert not good["errors"]
    assert "pointer" in good["flags"]
    for layout in good["layouts"].values():
        assert layout["size"] == 16
        assert layout["pointers"] == ["$.data.ptr[]"]
    assert bad["flags"] == ["unverified"]
