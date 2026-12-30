#!/usr/bin/env python3
"""Compare FreeBSD ioctl argument layouts across architectures."""

# Copyright (c) 2026 Ky Nguyen
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import json
import re
import subprocess
import tempfile
from collections.abc import Callable, Iterator
from dataclasses import asdict, dataclass
from enum import StrEnum
from pathlib import Path


class Arch(StrEnum):
    """Supported FreeBSD architectures."""

    AMD64 = "amd64"
    I386 = "i386"
    AARCH64 = "aarch64"
    ARMV7 = "armv7"


class Flag(StrEnum):
    """Flags used in the ioctl report."""

    POINTER = "pointer"
    SIZE = "size"
    ALIGNMENT = "alignment"
    COMMAND = "command"
    FIELDS = "field layout"
    UNVERIFIED = "unverified"


@dataclass(frozen=True)
class Target:
    """Clang triple, sys/ machine directory and extra flags."""

    triple: str
    machine: str
    cflags: tuple[str, ...] = ()


@dataclass(frozen=True)
class Field:
    """Member offset and size in bits."""

    offset_bits: int
    size_bits: int


@dataclass(frozen=True)
class ProbeStats:
    """Values from the probe's ioctl_abi_stats array."""

    command: int
    size: int
    alignment: int


@dataclass
class Layout:
    """Ioctl number and argument layout on a target."""

    command: str
    size: int
    alignment: int
    fields: dict[str, Field]
    pointers: list[str]

    @property
    def group_number(self) -> int:
        """Group and number: the low 16 bits of the ioctl command."""
        return int(self.command, 16) & 0xFFFF


@dataclass
class Report:
    """Per-target layouts and compiler diagnostics."""

    header: str
    line: int
    name: str
    flags: list[Flag]
    layouts: dict[Arch, Layout]
    errors: dict[Arch, str]


@dataclass
class Comparison:
    """Comparison of a compat ioctl with the native 32-bit ioctl."""

    target: Arch
    compat: Layout | None
    native: Layout | None
    differences: list[Flag]
    errors: dict[str, str]


@dataclass
class Pair:
    """Results for a NAME32/NAME pair across all hosts."""

    header: str
    line: int
    name: str
    compat_name: str
    comparisons: dict[Arch, Comparison]


ProbeResult = tuple[dict[str, Layout], dict[str, str]]

TARGETS = {
    Arch.AMD64: Target("x86_64-unknown-freebsd", "amd64"),
    Arch.I386: Target("i386-unknown-freebsd", "i386"),
    Arch.AARCH64: Target("aarch64-unknown-freebsd", "arm64"),
    Arch.ARMV7: Target("armv7-unknown-freebsd-gnueabihf", "arm"),
}
COMPAT32 = {Arch.AMD64: Arch.I386, Arch.AARCH64: Arch.ARMV7}
MACROS = {
    "_IOR": "g,n,t",
    "_IOW": "g,n,t",
    "_IOWR": "g,n,t",
    "_IOC_NEWTYPE": "cmd,t",
}
PREREQUISITES = (
    "sys/types.h",
    "sys/param.h",
    "sys/ioccom.h",
    "sys/socket.h",
    "sys/time.h",
    "net/if.h",
    "net/ethernet.h",
    "netinet/in.h",
    "bitstring.h",
)
# Top-level include links normally installed by include/Makefile.
SYSTEM_HEADERS = (
    "_semaphore.h",
    "aio.h",
    "errno.h",
    "fcntl.h",
    "linker_set.h",
    "poll.h",
    "stdarg.h",
    "stdatomic.h",
    "stdint.h",
    "syslog.h",
    "ucontext.h",
)
COMMENTS = re.compile(
    r"""("(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*')|/\*.*?\*/|//(?:\\\n|[^\n])*""", re.S
)
DEFINITION = re.compile(
    r"^[ \t]*#[ \t]*define[ \t\v]+([A-Za-z_]\w*)[ \t\v]+(?:"
    + "|".join(MACROS)
    + r")[ \t\v]*\(",
    re.M,
)
METADATA = re.compile(r"^!(\d+) = (.+)$", re.M)
HOLDER = re.compile(r'!DIGlobalVariable\(name: "ioctl_abi_type_(\d+)"')
STATS = re.compile(
    r"^@ioctl_abi_stats_(\d+) = .*?\bconstant \[3 x i64\]\s*"
    r"\[i64 (\d+), i64 (\d+), i64 (\d+)\]",
    re.M,
)


MEMBERS = re.compile(r"!\{\s*(?:!\d+(?:,\s*!\d+)*)?\s*\}")
MEMBER_ID = re.compile(r"!(\d+)")
PROPERTIES = {
    key: re.compile(rf"(?:\(|,\s*){key}:\s*({pattern})(?=,|\))")
    for key, pattern in {
        "name": r'"[^"]*"',
        "tag": r"\w+",
        "size": r"\d+",
        "offset": r"\d+",
        "type": r"!\d+",
        "baseType": r"!\d+",
        "elements": r"!\d+",
    }.items()
}


def definitions(source: str) -> dict[str, int]:
    """Return the physical line of each direct ioctl definition."""
    # Count vertical tabs as newlines to preserve line numbers in continued macros.
    source = COMMENTS.sub(
        lambda match: match[1] or " " + "\n" * match[0].count("\n"), source
    ).replace("\\\n", "\v")
    commands = {}
    for match in DEFINITION.finditer(source):
        start = match.start()
        line = 1 + source.count("\n", 0, start) + source.count("\v", 0, start)
        commands[match[1]] = line
    return commands


def property_of(node: str, name: str) -> str | None:
    """Read a named operand from an LLVM debug record."""
    match = PROPERTIES[name].search(node)
    return match[1] if match else None


def reference(node: str, name: str) -> str:
    """Return the metadata ID without the leading ! or raise ValueError if absent."""
    ref = property_of(node, name)
    if ref is None:
        raise ValueError(f"missing {name} in LLVM debug metadata")
    return ref[1:]


def payload_details(
    nodes: dict[str, str], holder: str
) -> tuple[dict[str, Field], list[str]]:
    """Follow embedded types, recording offsets from the start of the argument."""
    fields: dict[str, Field] = {}
    pointers: list[str] = []

    def walk(index: str, path: str, offset: int, parents: tuple[str, ...] = ()) -> None:
        # Check only the current path because members can share a type.
        if index in parents:
            raise ValueError("cycle in LLVM type metadata")
        if len(parents) >= 128:
            raise ValueError("LLVM type nesting exceeds 128 levels")
        parents = (*parents, index)
        node = nodes[index]
        tag = property_of(node, "tag")
        if tag == "DW_TAG_pointer_type":
            # The ioctl argument contains the pointer but not the data it points to.
            pointers.append(path)
        elif "!DIDerivedType(" in node:
            if tag not in (
                "DW_TAG_typedef",
                "DW_TAG_const_type",
                "DW_TAG_volatile_type",
                "DW_TAG_restrict_type",
                "DW_TAG_atomic_type",
            ):
                raise ValueError(f"unsupported LLVM derived type {tag}")
            walk(reference(node, "baseType"), path, offset, parents)
        elif tag == "DW_TAG_array_type":
            walk(reference(node, "baseType"), path + "[]", offset, parents)
        elif tag in ("DW_TAG_structure_type", "DW_TAG_union_type"):
            elements = nodes[reference(node, "elements")]
            if not MEMBERS.fullmatch(elements):
                raise ValueError("invalid LLVM member list")
            for member_index, member_id in enumerate(MEMBER_ID.findall(elements)):
                member = nodes[member_id]
                if property_of(member, "tag") != "DW_TAG_member":
                    raise ValueError(f"expected DW_TAG_member at !{member_id}")
                name = property_of(member, "name")
                name = name[1:-1] if name else f"<anonymous {member_index}>"
                child = f"{path}.{name}"
                child_offset = offset + int(property_of(member, "offset") or 0)
                fields[child] = Field(
                    child_offset, int(property_of(member, "size") or 0)
                )
                walk(reference(member, "baseType"), child, child_offset, parents)
        elif "!DIBasicType(" not in node and tag != "DW_TAG_enumeration_type":
            raise ValueError(f"unsupported LLVM type at !{index}")

    pointer = nodes[reference(holder, "type")]
    if property_of(pointer, "tag") != "DW_TAG_pointer_type":
        raise ValueError("expected a pointer to the ioctl argument")
    walk(reference(pointer, "baseType"), "$", 0)
    return fields, sorted(pointers)


def parse_probes(ir: str, names: list[str]) -> ProbeResult:
    """Match probe constants with their debug types by index."""
    nodes = dict(METADATA.findall(ir))
    holders = {
        match[1]: node for node in nodes.values() if (match := HOLDER.search(node))
    }
    stats = {
        index: ProbeStats(int(command), int(size), int(alignment))
        for index, command, size, alignment in STATS.findall(ir)
    }
    layouts, errors = {}, {}
    for index, name in enumerate(names):
        key = str(index)
        try:
            probe_stats = stats[key]
            fields, pointers = payload_details(nodes, holders[key])
        except KeyError as error:
            if key not in stats:
                errors[name] = f"cannot read ioctl_abi_stats_{key}"
            elif key not in holders:
                errors[name] = f"missing debug info for ioctl_abi_type_{key}"
            else:
                errors[name] = f"missing LLVM metadata !{error.args[0]}"
            continue
        except ValueError as error:
            errors[name] = f"cannot read LLVM probe: {error}"
            continue
        layouts[name] = Layout(
            f"0x{probe_stats.command:08x}",
            probe_stats.size,
            probe_stats.alignment,
            fields,
            pointers,
        )
    return layouts, errors


def probe_source(prefix: str, names: list[str]) -> str:
    """Emit constants for each command and a pointer to its argument type."""
    lines = [prefix]
    # Save the ioctl numbers before redefining the _IO* macros.
    for index, name in enumerate(names):
        lines.append(f"enum {{ ioctl_abi_cmd_{index} = {name} }};")

    # Make each macro expand to an expression of the argument type.
    for macro, parameters in MACROS.items():
        lines.extend(
            (f"#undef {macro}", f"#define {macro}({parameters}) (*(__typeof__(t) *)0)")
        )
    for index, name in enumerate(names):
        lines.extend(
            (
                f"__typeof__({name}) *ioctl_abi_type_{index};",
                f"const unsigned long long ioctl_abi_stats_{index}[3] = {{",
                f"    ioctl_abi_cmd_{index}, sizeof(__typeof__({name})),",
                f"    _Alignof(__typeof__({name})) }};",
            )
        )
    return "\n".join(lines)


def diagnostic(result: subprocess.CompletedProcess[str]) -> str:
    """Return the first error line from Clang."""
    for line in result.stderr.splitlines():
        if "error:" in line:
            return line.strip()
    return result.stderr.strip() or "Clang failed"


def probe(
    compiler: list[str], prefix: str, names: list[str], *, fallback: str | None = None
) -> ProbeResult:
    """Compile the ioctl definitions available on this target."""

    def compile_c(source: str, *options: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [*compiler, *options, "-"],
            input=source,
            capture_output=True,
            text=True,
            errors="replace",
        )

    result = compile_c(prefix, "-E", "-dM")
    if result.returncode:
        return {}, dict.fromkeys(names, diagnostic(result))
    active = definitions(result.stdout)
    available = [name for name in names if name in active]
    missing = [name for name in names if name not in active]
    layouts: dict[str, Layout] = {}
    if missing and fallback:
        layouts, errors = probe(compiler, fallback, missing)
    else:
        errors = dict.fromkeys(missing, "not defined for this target")

    def collect(batch: list[str]) -> None:
        """Retry smaller batches to find which ioctls failed to compile."""
        result = compile_c(
            probe_source(prefix, batch),
            "-S",
            "-emit-llvm",
            "-g",
            "-fstandalone-debug",
            "-o",
            "-",
        )
        if not result.returncode:
            checked, failed = parse_probes(result.stdout, batch)
            layouts.update(checked)
            errors.update(failed)
        elif len(batch) == 1:
            errors[batch[0]] = diagnostic(result)
        else:
            middle = len(batch) // 2
            collect(batch[:middle])
            collect(batch[middle:])

    if available:
        result = compile_c(prefix, "-fsyntax-only")
        if result.returncode:
            errors.update(dict.fromkeys(available, diagnostic(result)))
        else:
            collect(available)
    return layouts, errors


def flags_for(layouts: dict[Arch, Layout], errors: dict[Arch, str]) -> list[Flag]:
    """Compare available layouts and flag pointers even when sizes agree."""
    flags = []
    if any(layout.pointers for layout in layouts.values()):
        flags.append(Flag.POINTER)
    if len({layout.size for layout in layouts.values()}) > 1:
        flags.append(Flag.SIZE)
    if len({layout.alignment for layout in layouts.values()}) > 1:
        flags.append(Flag.ALIGNMENT)
    if len({layout.command for layout in layouts.values()}) > 1:
        flags.append(Flag.COMMAND)
    if layouts:
        first = next(iter(layouts.values()))
        if any(layout.fields != first.fields for layout in layouts.values()):
            flags.append(Flag.FIELDS)
    if errors:
        flags.append(Flag.UNVERIFIED)
    return flags


def compat_pairs(candidates: dict[str, int]) -> dict[str, str]:
    """Map NAME32 and NAME_32 to NAME in the same header."""
    pairs = {}
    for name in candidates:
        if not name.endswith("32"):
            continue
        native = name[:-3] if name.endswith("_32") else name[:-2]
        if native in candidates:
            pairs[name] = native
    return pairs


def distinct_commands(layouts: dict[str, Layout], name: str, native: str) -> bool:
    """Return whether both commands exist with different groups or numbers."""
    return (
        name in layouts
        and native in layouts
        and layouts[name].group_number != layouts[native].group_number
    )


def audit_pairs(
    compilers: dict[Arch, list[str]],
    prefix: str,
    include: str,
    candidates: dict[str, int],
    label: Path,
    selected: set[str],
    strip: Callable[[str], str],
) -> Iterator[Pair]:
    """Compare NAME32 with the native 32-bit ioctl."""
    pairs = {
        compat: native
        for compat, native in compat_pairs(candidates).items()
        if not selected or native in selected or compat in selected
    }
    if not pairs:
        return

    # Retry missing definitions with _KERNEL (e.g. FIODGNAME_32),
    # keeping the prerequisite headers in userland mode.
    compat_reports = {
        host: probe(
            [*compilers[host], "-DCOMPAT_FREEBSD32"],
            prefix + include,
            list(pairs),
            fallback=prefix + "#define _KERNEL 1\n" + include,
        )
        for host in COMPAT32
    }
    native_names = list(dict.fromkeys(pairs.values())) + list(pairs)
    native_reports = {
        arch: probe(compilers[arch], prefix + include, native_names)
        for arch in COMPAT32.values()
    }
    for compat_name, native_name in pairs.items():
        # A suffix can denote a size, as in VERIEXEC_SIGNED_LOAD32.
        # Only skip commands that are distinct in the userland headers.
        if all(
            distinct_commands(layouts, compat_name, native_name)
            for layouts, _ in native_reports.values()
        ):
            continue
        comparisons = {}
        for host, arch in COMPAT32.items():
            compat, compat_errors = compat_reports[host]
            native, native_errors = native_reports[arch]
            compat_layout = compat.get(compat_name)
            native_layout = native.get(native_name)
            errors = {}
            for target, name, layout, failures in (
                (host, compat_name, compat_layout, compat_errors),
                (arch, native_name, native_layout, native_errors),
            ):
                if layout is None:
                    errors[f"{target} {name}"] = strip(
                        failures.get(name, "no layout for this ioctl")
                    )
            differences = []
            if compat_layout is not None and native_layout is not None:
                # Skip pointer comparisons because compat structs may use uint32_t.
                if compat_layout.command != native_layout.command:
                    differences.append(Flag.COMMAND)
                if compat_layout.size != native_layout.size:
                    differences.append(Flag.SIZE)
                if compat_layout.fields != native_layout.fields:
                    differences.append(Flag.FIELDS)
            comparisons[host] = Comparison(
                arch, compat_layout, native_layout, differences, errors
            )
        yield Pair(
            str(label), candidates[compat_name], native_name, compat_name, comparisons
        )


def run(
    args: argparse.Namespace, root: Path, headers: list[Path]
) -> Iterator[Report | Pair]:
    """Check headers using the source tree's machine-dependent includes."""
    selected = set(args.command)
    prefix = "".join(f"#include <{name}>\n" for name in (*PREREQUISITES, *args.include))
    with tempfile.TemporaryDirectory(prefix="freebsd-ioctl-abi-") as directory:
        compilers = {}
        for arch, target in TARGETS.items():
            stage = Path(directory) / arch
            stage.mkdir()
            (stage / "machine").symlink_to(root / "sys" / target.machine / "include")
            if target.machine in ("amd64", "i386"):
                (stage / "x86").symlink_to(root / "sys/x86/include")
            for name in SYSTEM_HEADERS:
                (stage / name).symlink_to(root / "sys/sys" / name)
            for name in ("float.h", "floatingpoint.h"):
                (stage / name).symlink_to(Path("machine") / name)
            compilers[arch] = [
                args.clang,
                "-target",
                target.triple,
                "-nostdinc",
                "-I",
                str(stage),
                "-I",
                str(root / "sys"),
                "-I",
                str(root / "include"),
                "-x",
                "c",
                *target.cflags,
                *args.cflag,
            ]

        def strip(error: str) -> str:
            return error.replace(str(root) + "/", "")

        for header in headers:
            candidates = definitions(header.read_text(errors="replace"))
            include = f'#include "{header}"\n'
            label = header.relative_to(root) if root in header.parents else header
            if args.compat32:
                yield from audit_pairs(
                    compilers, prefix, include, candidates, label, selected, strip
                )
                continue
            pairs = compat_pairs(candidates)
            names = [name for name in candidates if not selected or name in selected]
            if not names:
                continue
            natives = [pairs[name] for name in names if name in pairs]
            probes = list(dict.fromkeys(names + natives))
            reports = {
                arch: probe(compiler, prefix + include, probes)
                for arch, compiler in compilers.items()
            }
            for name in names:
                if name in pairs and not all(
                    distinct_commands(reports[arch][0], name, pairs[name])
                    for arch in COMPAT32.values()
                ):
                    continue
                layouts = {
                    arch: checked[name]
                    for arch, (checked, _) in reports.items()
                    if name in checked
                }
                errors = {
                    arch: strip(failed[name])
                    for arch, (_, failed) in reports.items()
                    if name in failed
                }
                yield Report(
                    str(label),
                    candidates[name],
                    name,
                    flags_for(layouts, errors),
                    layouts,
                    errors,
                )


def print_report(rows: list[Report], show_all: bool, verbose: bool) -> None:
    """Group targets with identical results in the text report."""
    flagged = 0
    for row in rows:
        # The kernel copies the argument into an aligned buffer.
        if any(flag not in (Flag.ALIGNMENT, Flag.UNVERIFIED) for flag in row.flags):
            flagged += 1
        flags = [flag for flag in row.flags if verbose or flag != Flag.ALIGNMENT]
        if not flags and not show_all:
            continue
        status = (
            ", ".join("pointers" if flag == Flag.POINTER else flag for flag in flags)
            or "stable"
        )
        print(f"{row.header}:{row.line}: {row.name} [{status}]")
        values: dict[str, list[Arch]] = {}
        pointer_sets: dict[tuple[str, ...], list[Arch]] = {}
        for arch, layout in row.layouts.items():
            value = f"{layout.command}, {layout.size} bytes"
            if verbose:
                value += f", alignment {layout.alignment}"
            values.setdefault(value, []).append(arch)
            pointer_sets.setdefault(tuple(layout.pointers), []).append(arch)
        for value, arches in values.items():
            print(f"  {', '.join(arches)}: {value}")
        if len(pointer_sets) == 1 and len(row.layouts) == len(TARGETS):
            pointers = next(iter(pointer_sets))
            if pointers:
                print(f"  pointers: {', '.join(pointers)}")
        elif any(pointer_sets):
            for pointers, arches in pointer_sets.items():
                paths = ", ".join(pointers) or "none"
                print(f"  pointers ({', '.join(arches)}): {paths}")
        diagnostics: dict[str, list[Arch]] = {}
        for arch, error in row.errors.items():
            diagnostics.setdefault(error, []).append(arch)
        for error, arches in diagnostics.items():
            print(f"  {', '.join(arches)}: {error}")

    unverified = sum(bool(row.errors) for row in rows)
    checked = len(rows) - unverified
    print(
        f"{checked} checked on all targets, {flagged} flagged, {unverified} unverified"
    )


def print_pairs(rows: list[Pair]) -> None:
    """Show which NAME32 definitions match the native 32-bit ioctl."""
    for row in rows:
        print(f"{row.header}:{row.line}: {row.compat_name} vs {row.name}")
        errors = {}
        for host, comparison in row.comparisons.items():
            arch = comparison.target
            compat, native = comparison.compat, comparison.native
            if compat is None or native is None:
                errors.update(comparison.errors)
                result = "unverified"
            elif comparison.differences:
                changes = ", ".join(comparison.differences)
                result = (
                    f"differs in {changes}: "
                    f"{host} {compat.command}, {compat.size} bytes; "
                    f"{arch} {native.command}, {native.size} bytes"
                )
            else:
                result = f"matches, {native.command}, {native.size} bytes"
            print(f"  {host} vs {arch}: {result}")
        for target, error in errors.items():
            print(f"  {target}: {error}")


def main() -> None:
    """Check ioctl definitions and write a text or JSON report."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--all", action="store_true", help="show stable entries")
    parser.add_argument(
        "--cflag",
        action="append",
        default=[],
        help="Clang flag, repeatable (use --cflag=FLAG)",
    )
    parser.add_argument("--clang", default="clang", help="Clang executable")
    parser.add_argument(
        "--command", action="append", default=[], help="command name, repeatable"
    )
    parser.add_argument(
        "--compat32",
        action="store_true",
        help="compare native ioctls with their NAME32 definitions",
    )
    parser.add_argument(
        "--header",
        type=Path,
        action="append",
        default=[],
        help="header relative to source root, repeatable",
    )
    parser.add_argument(
        "--include", action="append", default=[], help="prerequisite header, repeatable"
    )
    parser.add_argument("--json", action="store_true", help="emit every result as JSON")
    parser.add_argument(
        "--src", type=Path, default=Path.cwd(), help="FreeBSD source root"
    )
    parser.add_argument(
        "-v",
        "--verbose",
        action="store_true",
        help="include alignment in the text report",
    )
    args = parser.parse_args()
    root = args.src.resolve()
    # ioccom.h defines the _IO* macros used by every probe.
    if not (root / "sys/sys/ioccom.h").is_file():
        parser.error(f"{root} is missing sys/sys/ioccom.h (use --src)")
    if args.header:
        headers = sorted({(root / header).resolve() for header in args.header})
    else:
        headers = sorted(
            header
            for directory in ("include", "sys")
            for header in (root / directory).rglob("*.h")
            if header.is_file()
        )
    reports = []
    pairs = []
    missing = set(args.command)
    try:
        for row in run(args, root, headers):
            missing.discard(row.name)
            if isinstance(row, Pair):
                missing.discard(row.compat_name)
                pairs.append(row)
            else:
                reports.append(row)
    except OSError as error:
        parser.error(str(error))

    if missing:
        names = ", ".join(sorted(missing))
        if args.compat32:
            parser.error(f"no matching pair for {names}")
        hint = (
            " (try --compat32)" if any(name.endswith("32") for name in missing) else ""
        )
        parser.error(f"no typed ioctl definitions for {names}{hint}")
    if not reports and not pairs:
        parser.error(
            "no matching ioctl pairs"
            if args.compat32
            else "no matching typed ioctl definitions"
        )

    if args.json:
        print(json.dumps([asdict(item) for item in pairs or reports], indent=2))
    elif args.compat32:
        print_pairs(pairs)
    else:
        print_report(reports, args.all, args.verbose)


if __name__ == "__main__":
    main()
