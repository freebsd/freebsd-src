/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright 2014, 2016, 2026 The FreeBSD Foundation
 *
 * Portions of this software were developed by Konstantin Belousov
 * under sponsorship from the FreeBSD Foundation.
 */

#ifndef _SYS_PROCCTLVAR_H_
#define	_SYS_PROCCTLVAR_H_

#ifdef _KERNEL

struct thread;
struct proc;

enum {
	PCTL_SLOCKED,
	PCTL_XLOCKED,
	PCTL_UNLOCKED,
};

struct procctl_cmd_info {
	int lock_tree;
	bool one_proc : 1;
	bool esrch_is_einval : 1;
	bool copyout_on_error : 1;
	bool no_nonnull_data : 1;
	bool need_candebug : 1;
	int copyin_sz;
	int copyout_sz;
	int (*exec)(struct thread *, struct proc *, void *);
	bool (*sapblk)(struct thread *, void *);
};

const struct procctl_cmd_info *procctl_get_cmd_info(int com);

#endif /* _KERNEL */
#endif
