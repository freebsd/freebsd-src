/*
 * Copyright (c) 2026 Advanced Micro Devices, Inc.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/param.h>
#include <sys/kexec.h>
#include <sys/mman.h>
#include <sys/sysctl.h>

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atf-c.h>

#define	NPHYSSEG	64

struct physseg {
	vm_paddr_t	start;
	vm_paddr_t	end;
};

/*
 * Fill segs with the vm_phys segments, parsed from vm.phys_segs, and return
 * how many there are.
 */
static int
get_phys_segs(struct physseg *segs, int max)
{
	char *buf, *line, *p;
	uintmax_t start, end;
	size_t len;
	bool have_start;
	int n;

	len = 0;
	ATF_REQUIRE(sysctlbyname("vm.phys_segs", NULL, &len, NULL, 0) == 0);
	buf = malloc(len);
	ATF_REQUIRE(buf != NULL);
	ATF_REQUIRE(sysctlbyname("vm.phys_segs", buf, &len, NULL, 0) == 0);

	n = 0;
	have_start = false;
	start = 0;
	p = buf;
	while (n < max && (line = strsep(&p, "\n")) != NULL) {
		if (sscanf(line, "start: %jx", &start) == 1) {
			have_start = true;
		} else if (have_start && sscanf(line, "end: %jx", &end) == 1) {
			have_start = false;
			segs[n].start = start;
			segs[n].end = end;
			n++;
		}
	}
	free(buf);
	return (n);
}

/*
 * Return a page-aligned physical address at or above min with at least size
 * bytes left in its vm_phys segment, or 0 if there is none.
 */
static vm_paddr_t
find_range(vm_paddr_t min, vm_size_t size)
{
	struct physseg segs[NPHYSSEG];
	vm_paddr_t start;
	int i, n;

	n = get_phys_segs(segs, nitems(segs));
	for (i = 0; i < n; i++) {
		start = roundup2(MAX(segs[i].start, min), PAGE_SIZE);
		if (segs[i].end > start && segs[i].end - start >= size)
			return (start);
	}
	return (0);
}

/*
 * Return a page-aligned physical address with at least two pages left in
 * its vm_phys segment.
 */
static vm_paddr_t
find_target(void)
{
	vm_paddr_t target;

	target = find_range(0, 2 * PAGE_SIZE);
	if (target == 0)
		atf_tc_skip("no usable vm_phys segment");
	return (target);
}

/*
 * Return a usable page above low whose distance from low has bit 31 set, or 0
 * if there is none.  Truncating that distance to an int makes it negative.
 */
static vm_paddr_t
find_far_target(vm_paddr_t low)
{
	struct physseg segs[NPHYSSEG];
	vm_paddr_t d, high;
	int i, n;

	n = get_phys_segs(segs, nitems(segs));
	for (i = 0; i < n; i++) {
		high = roundup2(MAX(segs[i].start, low + PAGE_SIZE), PAGE_SIZE);
		d = high - low;
		if ((d & 0x80000000) == 0)
			high = low + (d | 0x7fffffff) + 1;
		if (segs[i].end > high && segs[i].end - high >= PAGE_SIZE)
			return (high);
	}
	return (0);
}

static u_int
wired_pages(void)
{
	u_int v;
	size_t len;

	len = sizeof(v);
	ATF_REQUIRE(sysctlbyname("vm.stats.vm.v_wire_count", &v, &len, NULL,
	    0) == 0);
	return (v);
}

static void
require_kexec(void)
{
	if (kexec_load(0, 0, NULL, 0) == 0)
		return;
	if (errno == EPERM)
		atf_tc_skip("kexec_load not permitted (securelevel > 0?)");
	atf_tc_fail("kexec_load unload: %s", strerror(errno));
}

static bool
load_one(vm_paddr_t target, void *src)
{
	struct kexec_segment seg;

	memset(&seg, 0, sizeof(seg));
	seg.buf = src;
	seg.bufsz = PAGE_SIZE;
	seg.mem = target;
	seg.memsz = PAGE_SIZE;
	if (kexec_load(target, 1, &seg, 0) == 0)
		return (true);
	switch (errno) {
	case EINVAL:
	case ENOSYS:
	case EOPNOTSUPP:
		return (false);
	default:
		atf_tc_fail("kexec_load: %s", strerror(errno));
	}
}

/*
 * Skip unless a one page image can be staged at target.  Some configurations
 * reject every image (amd64 with LA57), and a test expecting EINVAL would then
 * pass without checking anything.
 */
static void
require_loadable(vm_paddr_t target, void *src)
{
	if (!load_one(target, src))
		atf_tc_skip("kexec_load_md rejected the image: %s",
		    strerror(errno));
	ATF_REQUIRE(kexec_load(0, 0, NULL, 0) == 0);
}

ATF_TC(kexec_copyin_fault);
ATF_TC_HEAD(kexec_copyin_fault, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "copyin failure while staging the first image is handled");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(kexec_copyin_fault, tc)
{
	struct kexec_segment seg;
	vm_paddr_t target;

	require_kexec();
	target = find_target();

	memset(&seg, 0, sizeof(seg));
	seg.buf = NULL;
	seg.bufsz = PAGE_SIZE;
	seg.mem = target;
	seg.memsz = PAGE_SIZE;
	ATF_REQUIRE_ERRNO(EFAULT, kexec_load(target, 1, &seg, 0) == -1);
	ATF_REQUIRE(kexec_load(0, 0, NULL, 0) == 0);
}

ATF_TC(kexec_load_unload);
ATF_TC_HEAD(kexec_load_unload, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "a staged image can be replaced and unloaded");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(kexec_load_unload, tc)
{
	vm_paddr_t target;
	void *src;

	require_kexec();
	target = find_target();

	src = mmap(NULL, PAGE_SIZE, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	ATF_REQUIRE(src != MAP_FAILED);
	memset(src, 0xa5, PAGE_SIZE);

	if (!load_one(target, src))
		atf_tc_skip("kexec_load_md rejected the image: %s",
		    strerror(errno));
	ATF_REQUIRE(load_one(target, src));
	ATF_REQUIRE(kexec_load(0, 0, NULL, 0) == 0);
	/* A second unload must not touch the already removed handler. */
	ATF_REQUIRE(kexec_load(0, 0, NULL, 0) == 0);
	ATF_REQUIRE(munmap(src, PAGE_SIZE) == 0);
}

static void
require_einval(vm_paddr_t mem, vm_size_t memsz, void *src)
{
	struct kexec_segment seg;
	int error, r;

	memset(&seg, 0, sizeof(seg));
	seg.buf = src;
	seg.bufsz = PAGE_SIZE;
	seg.mem = mem;
	seg.memsz = memsz;
	r = kexec_load(mem, 1, &seg, 0);
	error = errno;
	ATF_CHECK_MSG(r == -1 && error == EINVAL,
	    "mem %#jx memsz %#jx: kexec_load returned %d, errno %d",
	    (uintmax_t)mem, (uintmax_t)memsz, r, error);
}

ATF_TC(kexec_bad_segment);
ATF_TC_HEAD(kexec_bad_segment, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "unaligned or wrapping segments are rejected");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(kexec_bad_segment, tc)
{
	vm_paddr_t target;
	void *src;

	require_kexec();
	target = find_target();

	src = mmap(NULL, 2 * PAGE_SIZE, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	ATF_REQUIRE(src != MAP_FAILED);

	require_einval(target + 1, PAGE_SIZE, src);
	require_einval(target, PAGE_SIZE + 1, src);
	/* target + memsz wraps past the top of the physical address space. */
	require_einval(target, (vm_size_t)0 - PAGE_SIZE, src);

	ATF_REQUIRE(kexec_load(0, 0, NULL, 0) == 0);
	ATF_REQUIRE(munmap(src, 2 * PAGE_SIZE) == 0);
}

ATF_TC(kexec_bad_flags);
ATF_TC_HEAD(kexec_bad_flags, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "nonzero flags are rejected");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(kexec_bad_flags, tc)
{
	struct kexec_segment seg;
	vm_paddr_t target;
	void *src;

	require_kexec();

	/* An unload does not reach the MD code, so this runs everywhere. */
	ATF_REQUIRE_ERRNO(EINVAL,
	    kexec_load(0, 0, NULL, KEXEC_ON_CRASH) == -1);
	ATF_REQUIRE_ERRNO(EINVAL, kexec_load(0, 0, NULL, 0x80) == -1);

	target = find_target();
	src = mmap(NULL, PAGE_SIZE, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	ATF_REQUIRE(src != MAP_FAILED);
	require_loadable(target, src);

	memset(&seg, 0, sizeof(seg));
	seg.buf = src;
	seg.bufsz = PAGE_SIZE;
	seg.mem = target;
	seg.memsz = PAGE_SIZE;
	ATF_REQUIRE_ERRNO(EINVAL,
	    kexec_load(target, 1, &seg, KEXEC_ON_CRASH) == -1);

	ATF_REQUIRE(kexec_load(0, 0, NULL, 0) == 0);
	ATF_REQUIRE(munmap(src, PAGE_SIZE) == 0);
}

/* Large enough that the staging area needs more than a few page tables. */
#define	BIG_SEGMENT	(32 * 1024 * 1024)

ATF_TC(kexec_empty_segment);
ATF_TC_HEAD(kexec_empty_segment, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "a segment with memsz 0 is rejected");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(kexec_empty_segment, tc)
{
	struct kexec_segment seg[2];
	vm_paddr_t target;
	void *src;

	require_kexec();
	target = find_range(0, PAGE_SIZE + BIG_SEGMENT);
	if (target == 0)
		atf_tc_skip("no vm_phys segment with 32MB free");

	src = mmap(NULL, PAGE_SIZE, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	ATF_REQUIRE(src != MAP_FAILED);
	require_loadable(target, src);

	/* The empty segment sorts first, ahead of a large one. */
	memset(seg, 0, sizeof(seg));
	seg[0].mem = target;
	seg[1].buf = src;
	seg[1].bufsz = PAGE_SIZE;
	seg[1].mem = target + PAGE_SIZE;
	seg[1].memsz = BIG_SEGMENT;
	ATF_REQUIRE_ERRNO(EINVAL,
	    kexec_load(target + PAGE_SIZE, 2, seg, 0) == -1);

	ATF_REQUIRE(kexec_load(0, 0, NULL, 0) == 0);
	ATF_REQUIRE(munmap(src, PAGE_SIZE) == 0);
}

ATF_TC(kexec_overlapping_segments);
ATF_TC_HEAD(kexec_overlapping_segments, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "segments whose targets overlap are rejected");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(kexec_overlapping_segments, tc)
{
	struct kexec_segment seg[2];
	vm_paddr_t target;
	void *src;

	require_kexec();
	target = find_range(0, 3 * PAGE_SIZE);
	if (target == 0)
		atf_tc_skip("no vm_phys segment with 3 pages free");

	src = mmap(NULL, PAGE_SIZE, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	ATF_REQUIRE(src != MAP_FAILED);
	require_loadable(target, src);

	memset(seg, 0, sizeof(seg));
	seg[0].buf = src;
	seg[0].bufsz = PAGE_SIZE;
	seg[0].mem = target;
	seg[0].memsz = 2 * PAGE_SIZE;
	seg[1].buf = src;
	seg[1].bufsz = PAGE_SIZE;
	seg[1].mem = target + PAGE_SIZE;
	seg[1].memsz = 2 * PAGE_SIZE;
	ATF_REQUIRE_ERRNO(EINVAL, kexec_load(target, 2, seg, 0) == -1);

	ATF_REQUIRE(kexec_load(0, 0, NULL, 0) == 0);
	ATF_REQUIRE(munmap(src, PAGE_SIZE) == 0);
}

ATF_TC(kexec_distant_segments);
ATF_TC_HEAD(kexec_distant_segments, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "segments more than 2GB apart are sorted correctly");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(kexec_distant_segments, tc)
{
	struct kexec_segment seg[2];
	vm_paddr_t high, low;
	void *src;

	require_kexec();
	low = find_target();
	high = find_far_target(low);
	if (high == 0)
		atf_tc_skip("no usable page 2GB away from %#jx",
		    (uintmax_t)low);

	src = mmap(NULL, PAGE_SIZE, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	ATF_REQUIRE(src != MAP_FAILED);
	require_loadable(low, src);

	/* Pass them in descending order so that the kernel has to sort. */
	memset(seg, 0, sizeof(seg));
	seg[0].buf = src;
	seg[0].bufsz = PAGE_SIZE;
	seg[0].mem = high;
	seg[0].memsz = PAGE_SIZE;
	seg[1].buf = src;
	seg[1].bufsz = PAGE_SIZE;
	seg[1].mem = low;
	seg[1].memsz = PAGE_SIZE;
	ATF_REQUIRE_MSG(kexec_load(low, 2, seg, 0) == 0,
	    "segments at %#jx and %#jx: %s", (uintmax_t)low, (uintmax_t)high,
	    strerror(errno));

	ATF_REQUIRE(kexec_load(0, 0, NULL, 0) == 0);
	ATF_REQUIRE(munmap(src, PAGE_SIZE) == 0);
}

/* Generous bound on the pages wired to stage a one page image. */
#define	ONE_PAGE_WIRE_MAX	512

ATF_TC(kexec_high_segment);
ATF_TC_HEAD(kexec_high_segment, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "staging one page above 4GB wires a bounded number of pages");
	atf_tc_set_md_var(tc, "require.user", "root");
	atf_tc_set_md_var(tc, "require.memory", "4G");
}
ATF_TC_BODY(kexec_high_segment, tc)
{
	vm_paddr_t target;
	u_int after, before;
	void *src;

	require_kexec();
	target = find_range((vm_paddr_t)1 << 32, PAGE_SIZE);
	ATF_REQUIRE_MSG(target > 0, "no usable memory above 4GB");

	src = mmap(NULL, PAGE_SIZE, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	ATF_REQUIRE(src != MAP_FAILED);
	require_loadable(target, src);

	before = wired_pages();
	ATF_REQUIRE(load_one(target, src));
	after = wired_pages();
	ATF_REQUIRE(kexec_load(0, 0, NULL, 0) == 0);

	ATF_CHECK_MSG(after < before || after - before < ONE_PAGE_WIRE_MAX,
	    "staging one page at %#jx wired %u pages", (uintmax_t)target,
	    after - before);
	ATF_REQUIRE(munmap(src, PAGE_SIZE) == 0);
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, kexec_bad_flags);
	ATF_TP_ADD_TC(tp, kexec_bad_segment);
	ATF_TP_ADD_TC(tp, kexec_copyin_fault);
	ATF_TP_ADD_TC(tp, kexec_distant_segments);
	ATF_TP_ADD_TC(tp, kexec_empty_segment);
	ATF_TP_ADD_TC(tp, kexec_high_segment);
	ATF_TP_ADD_TC(tp, kexec_load_unload);
	ATF_TP_ADD_TC(tp, kexec_overlapping_segments);
	return (atf_no_error());
}
