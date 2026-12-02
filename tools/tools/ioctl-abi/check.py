#!/usr/bin/env python3
# Copyright (c) 2026 Ky Nguyen
#
# SPDX-License-Identifier: BSD-2-Clause

"""Compare FreeBSD ioctl argument layouts on amd64 and i386."""

import argparse
import json
import re
import subprocess
import tempfile
from pathlib import Path


TARGETS = {
    "amd64": "x86_64-unknown-freebsd",
    "i386": "i386-unknown-freebsd",
}
MACROS = {
    "_IOR": "g,n,t",
    "_IOW": "g,n,t",
    "_IOWR": "g,n,t",
    "_IOC_NEWTYPE": "cmd,t",
}
PREREQUISITES = (
    "sys/types.h", "sys/ioccom.h", "sys/socket.h", "sys/time.h",
    "net/if.h", "net/ethernet.h", "netinet/in.h", "bitstring.h",
)
# Top-level include links normally installed by include/Makefile.
SYSTEM_HEADERS = (
    "_semaphore.h", "aio.h", "errno.h", "fcntl.h", "linker_set.h", "poll.h",
    "stdarg.h", "stdatomic.h", "stdint.h", "syslog.h", "ucontext.h",
)
COMMENTS = re.compile(
    r"""("(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*')|/\*.*?\*/|//[^\n]*""", re.S
)
DEFINITION = re.compile(
    r"^[ \t]*#[ \t]*define[ \t\v]+([A-Za-z_]\w*)[ \t\v]+(?:"
    + "|".join(MACROS) + r")[ \t\v]*\(", re.M
)
METADATA = re.compile(r"^!(\d+) = (.+)$", re.M)
HOLDER = re.compile(r'!DIGlobalVariable\(name: "ioctl_abi_type_(\d+)"')
STATS = re.compile(
    r"^@ioctl_abi_stats_(\d+) = .*?\bconstant \[3 x i64\]\s*"
    r"\[i64 (\d+), i64 (\d+), i64 (\d+)\]", re.M
)


def definitions(source):
    # Preserve physical line numbers through comment removal and continuation.
    source = COMMENTS.sub(
        lambda match: match[1] or " " + "\n" * match[0].count("\n"), source
    ).replace("\\\n", "\v")
    return {m[1]: source.count("\n", 0, m.start())
            + source.count("\v", 0, m.start()) + 1
            for m in DEFINITION.finditer(source)}


def property_of(node, name, pattern=r"\d+"):
    match = re.search(rf"(?:\(|,\s*){name}:\s*({pattern})(?=,|\))", node)
    return match[1] if match else None


def reference(node, name):
    ref = property_of(node, name, r"!\d+")
    if ref is None:
        raise ValueError(f"missing {name} in LLVM debug metadata")
    return ref[1:]


def payload_details(nodes, holder):
    fields, pointers = {}, []

    def walk(index, path, offset):
        node = nodes[index]
        tag = property_of(node, "tag", r"\w+")
        if tag == "DW_TAG_pointer_type":
            pointers.append(path)
        elif "!DIDerivedType(" in node:
            if tag not in ("DW_TAG_typedef", "DW_TAG_const_type",
                           "DW_TAG_volatile_type", "DW_TAG_restrict_type",
                           "DW_TAG_atomic_type"):
                raise ValueError(f"unsupported LLVM derived type {tag}")
            walk(reference(node, "baseType"), path, offset)
        elif tag == "DW_TAG_array_type":
            walk(reference(node, "baseType"), path + "[]", offset)
        elif tag in ("DW_TAG_structure_type", "DW_TAG_union_type"):
            elements = nodes[reference(node, "elements")]
            if not re.fullmatch(r"!\{\s*(?:!\d+(?:,\s*!\d+)*)?\s*\}", elements):
                raise ValueError("unrecognized LLVM member list")
            for member_index, member_id in enumerate(re.findall(r"!(\d+)", elements)):
                member = nodes[member_id]
                if property_of(member, "tag", r"\w+") != "DW_TAG_member":
                    raise ValueError("unrecognized LLVM record member")
                name = property_of(member, "name", r'"[^"]*"')
                name = name[1:-1] if name else f"<anonymous {member_index}>"
                child = f"{path}.{name}"
                child_offset = offset + int(property_of(member, "offset") or 0)
                fields[child] = {
                    "offset_bits": child_offset,
                    "size_bits": int(property_of(member, "size") or 0),
                }
                walk(reference(member, "baseType"), child, child_offset)
        elif "!DIBasicType(" not in node and tag != "DW_TAG_enumeration_type":
            raise ValueError("unrecognized LLVM payload type")

    pointer = nodes[reference(holder, "type")]
    if property_of(pointer, "tag", r"\w+") != "DW_TAG_pointer_type":
        raise ValueError("unrecognized LLVM probe holder")
    walk(reference(pointer, "baseType"), "$", 0)
    return fields, sorted(pointers)


def parse_probes(ir, names):
    nodes = dict(METADATA.findall(ir))
    holders = {match[1]: node for node in nodes.values()
               if (match := HOLDER.search(node))}
    stats = {index: (command, size, alignment)
             for index, command, size, alignment in STATS.findall(ir)}
    layouts, errors = {}, {}
    for index, name in enumerate(names):
        key = str(index)
        try:
            command, size, alignment = map(int, stats[key])
            fields, pointers = payload_details(nodes, holders[key])
        except (KeyError, RecursionError):
            errors[name] = "cannot read LLVM probe: missing or invalid metadata"
            continue
        except ValueError as error:
            errors[name] = f"cannot read LLVM probe: {error}"
            continue
        layouts[name] = {
            "command": f"0x{command:08x}", "size": size, "alignment": alignment,
            "fields": fields, "pointers": pointers,
        }
    return layouts, errors


def probe_source(prefix, names):
    lines = [prefix]
    for index, name in enumerate(names):
        lines.append(f"enum {{ ioctl_abi_cmd_{index} = {name} }};")

    # Save command values before redefining the macros to expose payload types.
    for macro, parameters in MACROS.items():
        lines.extend((f"#undef {macro}",
                      f"#define {macro}({parameters}) (*(__typeof__(t) *)0)"))
    for index, name in enumerate(names):
        lines.extend((
            f"__typeof__({name}) *ioctl_abi_type_{index};",
            f"const unsigned long long ioctl_abi_stats_{index}[3] = {{",
            f"    ioctl_abi_cmd_{index}, sizeof(__typeof__({name})),",
            f"    _Alignof(__typeof__({name})) }};",
        ))
    return "\n".join(lines)


def diagnostic(result):
    for line in result.stderr.splitlines():
        if "error:" in line:
            return line.strip()
    return result.stderr.strip() or "Clang failed"


def probe(compiler, prefix, names):
    def compile_c(source, *options):
        return subprocess.run([*compiler, *options, "-"], input=source,
                              capture_output=True, text=True, errors="replace")

    result = compile_c(prefix, "-E", "-dM")
    if result.returncode:
        return {}, dict.fromkeys(names, diagnostic(result))
    active = definitions(result.stdout)
    available = [name for name in names if name in active]
    errors = {name: "typed macro inactive under these compiler flags"
              for name in names if name not in active}
    layouts = {}

    def collect(batch):
        result = compile_c(probe_source(prefix, batch), "-S", "-emit-llvm",
                           "-g", "-fstandalone-debug", "-o", "-")
        if not result.returncode:
            checked, failed = parse_probes(result.stdout, batch)
            layouts.update(checked)
            errors.update(failed)
        elif len(batch) == 1:
            errors[batch[0]] = diagnostic(result)
        else:
            # Isolate a macro that Clang cannot compile.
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


def flags_for(layouts, errors):
    flags = []
    if any(layout["pointers"] for layout in layouts.values()):
        flags.append("pointer")
    if len(layouts) == len(TARGETS):
        first, second = layouts.values()
        flags.extend(key for key in ("size", "alignment", "command")
                     if first[key] != second[key])
        if first["fields"] != second["fields"]:
            flags.append("field layout")
    if errors:
        flags.append("unverified")
    return flags


def run(args, root, headers):
    selected = set(args.command)
    prefix = "".join(
        f"#include <{name}>\n" for name in (*PREREQUISITES, *args.include)
    )
    with tempfile.TemporaryDirectory(prefix="freebsd-ioctl-abi-") as directory:
        compilers = {}
        for arch, target in TARGETS.items():
            stage = Path(directory) / arch
            stage.mkdir()
            (stage / "machine").symlink_to(root / "sys" / arch / "include")
            (stage / "x86").symlink_to(root / "sys/x86/include")
            for name in SYSTEM_HEADERS:
                (stage / name).symlink_to(root / "sys/sys" / name)
            for name in ("float.h", "floatingpoint.h"):
                (stage / name).symlink_to(Path("machine") / name)
            compilers[arch] = [
                args.clang, "-target", target, "-nostdinc", "-I", str(stage),
                "-I", str(root / "sys"), "-I", str(root / "include"),
                "-x", "c", *args.cflag,
            ]

        for header in headers:
            candidates = definitions(header.read_text(errors="replace"))
            names = [name for name in candidates if not selected or name in selected]
            if not names:
                continue
            source = prefix + f'#include "{header}"\n'
            reports = {arch: probe(compiler, source, names)
                       for arch, compiler in compilers.items()}
            label = header.relative_to(root) if root in header.parents else header
            for name in names:
                layouts = {arch: checked[name] for arch, (checked, _) in reports.items()
                           if name in checked}
                errors = {arch: failed[name].replace(str(root) + "/", "")
                          for arch, (_, failed) in reports.items() if name in failed}
                yield {
                    "header": str(label),
                    "line": candidates[name],
                    "name": name,
                    "flags": flags_for(layouts, errors),
                    "layouts": layouts,
                    "errors": errors,
                }


def print_report(rows, show_all):
    for row in rows:
        if not row["flags"] and not show_all:
            continue
        status = ", ".join(row["flags"]) or "stable"
        print(f"{row['header']}:{row['line']}: {row['name']} [{status}]")
        for arch, layout in row["layouts"].items():
            pointers = ", ".join(layout["pointers"])
            detail = f"; pointers: {pointers}" if pointers else ""
            print(f"  {arch}: {layout['command']}, {layout['size']} bytes, "
                  f"alignment {layout['alignment']}{detail}")
        for arch, error in row["errors"].items():
            print(f"  {arch}: {error}")

    unverified = sum(bool(row["errors"]) for row in rows)
    flagged = sum(any(flag != "unverified" for flag in row["flags"]) for row in rows)
    print(f"{len(rows)} candidates, {len(rows) - unverified} checked on both ABIs, "
          f"{flagged} with ABI findings, {unverified} unverified")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--src", type=Path, default=Path.cwd(),
                        help="FreeBSD source root")
    parser.add_argument("--clang", default="clang", help="Clang executable")
    parser.add_argument("--header", type=Path, action="append", default=[],
                        help="header relative to source root, repeatable")
    parser.add_argument("--command", action="append", default=[],
                        help="command name, repeatable")
    parser.add_argument("--include", action="append", default=[],
                        help="prerequisite header, repeatable")
    parser.add_argument("--cflag", action="append", default=[],
                        help="Clang flag, repeatable (use --cflag=FLAG)")
    parser.add_argument("--all", action="store_true", help="show stable entries")
    parser.add_argument("--json", action="store_true", help="emit every result as JSON")
    args = parser.parse_args()
    root = args.src.resolve()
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
    try:
        rows = list(run(args, root, headers))
    except OSError as error:
        parser.error(str(error))
    if not rows:
        parser.error("no matching typed ioctl definitions")
    missing = set(args.command) - {row["name"] for row in rows}
    if missing:
        parser.error("no typed definitions for " + ", ".join(sorted(missing)))
    if args.json:
        print(json.dumps(rows, indent=2))
    else:
        print_report(rows, args.all)


if __name__ == "__main__":
    main()
