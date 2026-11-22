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

#include <sys/procctl.h>

struct thread;
struct proc;

enum {
	PCTL_SLOCKED,
	PCTL_XLOCKED,
	PCTL_UNLOCKED,
};

union procctl_x {
	struct procctl_reaper_status rs;
	struct procctl_reaper_pids rp;
	struct procctl_reaper_kill rk;
	int flags;
};

struct procctl_cmd_info {
	int lock_tree;
	bool one_proc : 1;
	bool esrch_is_einval : 1;
	bool copyout_on_error : 1;
	bool no_nonnull_data : 1;
	bool need_candebug : 1;
	bool cap_enabled : 1;
	int copyin_sz;
	int copyout_sz;
	int (*exec)(struct thread *, struct proc *, void *);
	bool (*sapblk)(struct thread *, void *);
#ifdef COMPAT_FREEBSD32
	int (*copyin32)(struct thread *, union procctl_x *, void *);
#endif
};

extern const struct procctl_cmd_info procctl_md_cmds_info[];
extern const int procctl_md_cmds_info_nitems;

const struct procctl_cmd_info *procctl_get_cmd_info(int com);

#ifdef COMPAT_FREEBSD32
int freebsd32_procctl_copyin_reap_getpids(struct thread *td,
    union procctl_x *x, void *data);
#endif

#endif /* _KERNEL */
#endif
