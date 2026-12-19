# ioctl ABI checker

Compare ioctl argument layouts on amd64 and i386. Run from the FreeBSD
source root with Python 3.8 or later and Clang.

```sh
python3 tools/tools/ioctl-abi/check.py --header sys/net/bpf.h \
    --command BIOCGBLEN --command BIOCSETF --all
```

```text
sys/net/bpf.h:130: BIOCGBLEN [stable]
  amd64: 0x40044266, 4 bytes, alignment 4
  i386: 0x40044266, 4 bytes, alignment 4
sys/net/bpf.h:132: BIOCSETF [pointer, size, alignment, command, field layout]
  amd64: 0x80104267, 16 bytes, alignment 8; pointers: $.bf_insns
  i386: 0x80084267, 8 bytes, alignment 4; pointers: $.bf_insns
2 candidates, 2 checked on both ABIs, 1 with ABI findings, 0 unverified
```

Omit `--header` and `--command` to scan `sys/` and `include/`. The scan
covers header macros defined directly with `_IOR`, `_IOW`, `_IOWR`, or
`_IOC_NEWTYPE`. It skips aliases, wrapper macros, raw command numbers,
and definitions in C files.

The text report shows findings and unverified entries. Add `--all` to
include stable entries, or use `--json` for the full report.

The checker compares command values, argument sizes, alignment, and field
layouts. It reports pointers even when the argument size stays the same.
Pointer paths start at `$` and use `[]` for array elements. JSON reports
field sizes and offsets in bits, and argument size and alignment in bytes.
Check the driver to see whether it already handles a reported difference.

For an unverified entry, check the diagnostic for each target. Use
`--include HEADER` for prerequisite headers and `--cflag=FLAG` for
preprocessor definitions or include paths. Both options can be repeated,
as can `--header` and `--command`. Use `--src DIR` to run from outside
the source tree and `--clang PATH` to select a compiler.

The checker reads constants and debug type records from the LLVM IR
Clang emits for its C probes. Changes to that text format may require
parser updates. Missing probe records, unresolved references, and
unsupported type forms leave the entry unverified.
