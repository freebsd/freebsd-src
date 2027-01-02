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

SRCTOP = Path(os.environ.get("SRCTOP") or Path(__file__).resolve().parents[3])
MFI = "sys/dev/mfi/mfi_ioctl.h"


def run_check(*args: str) -> str:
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


def test_compat_headers() -> None:
    report = run_check(
        "--compat32",
        "--header",
        "sys/sys/mpt_ioctl.h",
        "--header",
        "sys/sys/ipmi.h",
        "--header",
        "sys/sys/filio.h",
        "--header",
        "sys/dev/veriexec/veriexec_ioctl.h",
        "--json",
    )
    pairs = {row["compat_name"]: row for row in json.loads(report)}
    assert "VERIEXEC_SIGNED_LOAD32" not in pairs
    for name in ("MPTIO_READ_CFG_PAGE32", "IPMICTL_SEND_COMMAND_32", "FIODGNAME_32"):
        result = pairs[name]["comparisons"]["amd64"]
        assert not result["errors"]
        assert not result["differences"]
    arm = pairs["FIODGNAME_32"]["comparisons"]["aarch64"]
    assert not arm["errors"]
    assert not arm["differences"]


def test_compat_numbers(tmp_path: Path) -> None:
    header = tmp_path / "numbers.h"
    header.write_text("""
#define FOO _IOW('T', 1, int)
#define FOO32 _IOW('T', 2, int)
#define BAR _IOW('T', 3, int)
#define BAR_32 _IOW('U', 3, int)
#define BAZ _IOW('T', 4, int)
#define BAZ_32 _IOR('T', 4, int)
#define CMD _IOW('T', 5, int)
#ifdef COMPAT_FREEBSD32
#define CMD32 _IOW('T', 6, int)
#endif
""")
    args = ("--header", str(header), "--json")
    rows = json.loads(run_check(*args))
    assert {row["name"] for row in rows} == {
        "FOO",
        "FOO32",
        "BAR",
        "BAR_32",
        "BAZ",
        "CMD",
    }
    pairs = json.loads(run_check(*args, "--compat32"))
    assert {pair["compat_name"] for pair in pairs} == {"BAZ_32", "CMD32"}
    for pair in pairs:
        for result in pair["comparisons"].values():
            assert result["differences"] == ["command"]
