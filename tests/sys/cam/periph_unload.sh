#
# Copyright (c) 2026 Advanced Micro Devices, Inc.
#
# SPDX-License-Identifier: BSD-2-Clause
#

atf_test_case devmatch_after_unload cleanup

devmatch_after_unload_head()
{
	atf_set "descr" "XPT_DEV_MATCH after unloading a periph driver; an" \
	    "unfixed kernel panics here rather than failing"
	atf_set "require.user" "root"
}

devmatch_after_unload_body()
{
	if kldstat -q -m ctl; then
		atf_skip "ctl(4) is already present"
	fi
	kldload ctl || atf_skip "cannot load ctl(4)"
	touch ctl.loaded

	# ctlfeperiphdeinit() returns EBUSY while ctlfe has units, and it
	# attaches one to every SIM that supports target mode, so the unload
	# can legitimately fail on such a machine.
	kldunload ctl || atf_skip "ctl(4) could not be unloaded (ctlfe attached?)"
	rm -f ctl.loaded

	# devlist issues XPT_DEV_MATCH, which walks periph_drivers[] to the
	# NULL terminator.  Before the fix the unload left the last slot
	# pointing into the unmapped module and this faulted in the kernel,
	# so the check is that it returns at all.
	#
	# Only the removal of the last entry is covered.  A driver loaded at
	# runtime is always last, and ctl(4) is the only one in the tree that
	# unregisters, so the duplicate left by removing any other entry
	# cannot be reached from userland.
	atf_check -o ignore camcontrol devlist
}

devmatch_after_unload_cleanup()
{
	# Only undo what the body did: ctl(4) may belong to the operator.
	if [ -f ctl.loaded ]; then
		kldunload ctl > /dev/null 2>&1
	fi
}

atf_init_test_cases()
{
	atf_add_test_case devmatch_after_unload
}
