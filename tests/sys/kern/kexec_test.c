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

/*
 * Return a page-aligned physical address with at least two pages left in
 * its vm_phys segment, parsed from vm.phys_segs.
 */
static vm_paddr_t
find_target(void)
{
	char *buf, *line, *p;
	uintmax_t start, end;
	vm_paddr_t target;
	size_t len;
	bool have_start;

	len = 0;
	ATF_REQUIRE(sysctlbyname("vm.phys_segs", NULL, &len, NULL, 0) == 0);
	buf = malloc(len);
	ATF_REQUIRE(buf != NULL);
	ATF_REQUIRE(sysctlbyname("vm.phys_segs", buf, &len, NULL, 0) == 0);

	target = 0;
	have_start = false;
	start = 0;
	p = buf;
	while ((line = strsep(&p, "\n")) != NULL) {
		if (sscanf(line, "start: %jx", &start) == 1) {
			have_start = true;
		} else if (have_start && sscanf(line, "end: %jx", &end) == 1) {
			have_start = false;
			start = roundup2(start, PAGE_SIZE);
			if (end > start && end - start >= 2 * PAGE_SIZE) {
				target = start;
				break;
			}
		}
	}
	free(buf);
	if (target == 0)
		atf_tc_skip("no usable vm_phys segment");
	return (target);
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

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, kexec_bad_segment);
	ATF_TP_ADD_TC(tp, kexec_copyin_fault);
	ATF_TP_ADD_TC(tp, kexec_load_unload);
	return (atf_no_error());
}
