# ioctl ABI checker

Compare ioctl argument layouts on amd64 and i386. The checker uses Clang
and the headers in the source tree.

From the FreeBSD source root, run:

```sh
make -C tools/tools/ioctl-abi
tools/tools/ioctl-abi/check --header sys/net/bpf.h --command BIOCSETF
```

For a full scan, omit `--header` and `--command`. The checker looks for
direct uses of `_IOR`, `_IOW`, `_IOWR`, and `_IOC_NEWTYPE` in macro
definitions in headers under `sys/` and `include/`. Use `--all` to show
stable commands in the text report, or `--json` to get every result as JSON.

The report shows changes to command values, argument sizes, alignment,
and field layouts. It also lists pointers in the argument, even if its
size stays the same. Pointer paths start at `$` and use `[]` for array
elements. JSON reports field sizes and offsets in bits, and argument
size and alignment in bytes.

If an entry is marked `unverified`, check the diagnostic for each target.
Use `--include HEADER` to add a prerequisite and `--cflag=FLAG` to pass
defines or include paths to Clang. Both options can be repeated, as can
`--header` and `--command`. Use `--src DIR` to point to a checkout from
another directory and `--clang PATH` to pick a compiler.

The scan skips aliases, wrapper macros, raw command numbers, and
definitions in C files. Check the driver to see whether it already
handles a reported difference.
