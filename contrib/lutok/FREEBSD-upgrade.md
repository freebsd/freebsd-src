# lutok

## Introduction

This document contains a collection of notes specific merging new lutok
releases in to `:main`.  These notes are loosely based on instructions
available in the [FreeBSD Committer's Guide][vendor-import-git-page].

## Project Release Information

The Lutok source code is hosted on [GitHub][github-project-page].
See the [project releases][github-project-releases] page for the latest release.

[github-project-releases]: https://github.com/freebsd/lutok/releases

## Importing New Releases Into the Vendor Branch

The latest Lutok version is imported into the vendor branch,
[vendor/lutok][vendor-lutok-branch], using the process discussed in the
[Committer's Guide][vendor-import-git-page].

[vendor-lutok-branch]: https://cgit.freebsd.org/src/tree/?h=vendor/lutok

## Preparing the Sources for Commit

### The "Merge From Vendor" (MFV) Process

To merge the vendor branch into head, do something like this:

```
% cd "${SRCTOP}/contrib/lutok"
% git subtree merge -P contrib/lutok freebsd/vendor/lutok/<release-tag>
% git rm --force $(cat FREEBSD-Xlist)
```
Resolve any conflicts that may arise after running `git rm`.

### Regenerating Generated Files

Once the initial MFV is done, all generated files (headers, manpages) must be
regenerated and committed to the source tree.  The recommended way of doing so
is by using the release files already imported into the vendor branch, where
possible.  You can use a set of commands similar to the following:

```
% mkdir /tmp/lutok
% cd /tmp/lutok
% .../vendor/lutok/dist/configure \
    --prefix=/ \
    --exec-prefix=/usr \
    --datarootdir=/usr/share
% gmake all
% for infile in config.h.in "$(find doc -name "*.in")"; do \
    cp "${infile%.in}" .../"base/head/contrib/lutok/${infile%/*}"; \
  done
```
Please do NOT run './configure' straight from the `dist` directory of the
vendor branch: this risks introducing unwanted build products into the source
tree.

### Updating Makefiles

Finally, make sure to update the reachover Makefiles accordingly.  Here are
some directories/ and `Makefile`s of interest at time of writing:

- `lib/lutok/...`
- `usr.bin/kyua/...`

## Pruning Unnecessary Files

Files and directories under `contrib/lutok` were pruned using the following
example command:

```
% cd "${SRCTOP}/contrib/lutok"
% sh -c 'for F in `grep -v FreeBSD FREEBSD-Xlist`; do rm -Rf ./${F} ; done'
```

## Contributing Changes

To make local changes to lutok, simply commit the changes to the `:main`
branch.  Never make local changes on the vendor branch which have not already
been merged into the upstream source repository!

Please contribute back to the [GitHub project][github-project-page] to ease
future release updates.

## Testing Changes

Test the build (keeping in mind the `WITH_TESTS`/`WITHOUT_TESTS` build knobs).
If all looks good, you are ready to commit!

[github-project-page]: https://github.com/freebsd/lutok/
[vendor-import-git-page]: https://docs.freebsd.org/en/articles/committers-guide/#vendor-import-git
