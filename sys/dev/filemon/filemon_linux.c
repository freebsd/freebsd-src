/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026, David E. O'Brien.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

/*
 * filemon(4) support for Linuxulator processes.
 *
 * filemon(4) only wraps the native (and freebsd32) syscall tables, so a
 * Linux binary run under a traced process (e.g., a Linux cross toolchain
 * run by bmake in meta mode) produced only E, F and X records.  This
 * module wraps the file-related entries of the Linux syscall table and
 * hands successful operations to filemon(4) for logging.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/fcntl.h>
#include <sys/kernel.h>
#include <sys/module.h>
#include <sys/proc.h>
#include <sys/sysent.h>
#include <machine/atomic.h>

#ifdef FILEMON_LINUX32
#if defined(__amd64__)
#include <amd64/linux32/linux.h>
#include <amd64/linux32/linux32_proto.h>
#include <amd64/linux32/linux32_syscall.h>
#else
#error Only amd64 is supported.
#endif
#define	MODNAME		filemon_linux32
#define	LINUXMOD	linux
#define	LSYS(name)	LINUX32_SYS_linux_##name
#define	LMAXSYSCALL	LINUX32_SYS_MAXSYSCALL
#define	LSYSENT		linux32_sysent
#else
#if defined(__amd64__)
#include <amd64/linux/linux.h>
#include <amd64/linux/linux_proto.h>
#include <amd64/linux/linux_syscall.h>
#define	LINUXMOD	linux64
#elif defined(__aarch64__)
#include <arm64/linux/linux.h>
#include <arm64/linux/linux_proto.h>
#include <arm64/linux/linux_syscall.h>
#define	LINUXMOD	linux64elf
#elif defined(__i386__)
#include <i386/linux/linux.h>
#include <i386/linux/linux_proto.h>
#include <i386/linux/linux_syscall.h>
#define	LINUXMOD	linux
#else
#error Only aarch64, amd64 and i386 are supported.
#endif
#define	MODNAME		filemon_linux
#define	LSYS(name)	LINUX_SYS_linux_##name
#define	LMAXSYSCALL	LINUX_SYS_MAXSYSCALL
#define	LSYSENT		linux_sysent
#endif

#include <compat/linux/linux_file.h>

#include <dev/filemon/filemon.h>

/* The arm64 Linux ABI only has the *at() forms of these syscalls. */
#ifndef __aarch64__
#define	FILEMON_LINUX_LEGACY
#endif

extern struct sysent LSYSENT[];

static sy_call_t *filemon_linux_orig[LMAXSYSCALL];

#define	ORIG(name, td, uap)	(filemon_linux_orig[LSYS(name)]((td), (uap)))

static int
filemon_linux_fd(int dfd)
{

	return (dfd == LINUX_AT_FDCWD ? AT_FDCWD : dfd);
}

static int
filemon_linux_oflags(int lflags)
{

	switch (lflags & LINUX_O_ACCMODE) {
	case LINUX_O_WRONLY:
		return (O_WRONLY);
	case LINUX_O_RDWR:
		return (O_RDWR);
	default:
		return (O_RDONLY);
	}
}

static int
filemon_linux_chdir(struct thread *td, void *arg)
{
	struct linux_chdir_args *uap = arg;
	int ret;

	if ((ret = ORIG(chdir, td, uap)) == 0)
		filemon_log_chdir(td, uap->path);

	return (ret);
}

static int
filemon_linux_openat(struct thread *td, void *arg)
{
	struct linux_openat_args *uap = arg;
	int ret;

	if ((ret = ORIG(openat, td, uap)) == 0)
		filemon_log_open(td, uap->filename,
		    filemon_linux_oflags(uap->flags),
		    filemon_linux_fd(uap->dfd));

	return (ret);
}

static int
filemon_linux_renameat(struct thread *td, void *arg)
{
	struct linux_renameat_args *uap = arg;
	int ret;

	if ((ret = ORIG(renameat, td, uap)) == 0)
		filemon_log_rename(td, uap->oldname, uap->newname);

	return (ret);
}

static int
filemon_linux_renameat2(struct thread *td, void *arg)
{
	struct linux_renameat2_args *uap = arg;
	int ret;

	if ((ret = ORIG(renameat2, td, uap)) == 0)
		filemon_log_rename(td, uap->oldname, uap->newname);

	return (ret);
}

static int
filemon_linux_unlinkat(struct thread *td, void *arg)
{
	struct linux_unlinkat_args *uap = arg;
	int ret;

	/* Like filemon(4), do not log rmdir. */
	if ((ret = ORIG(unlinkat, td, uap)) == 0 &&
	    (uap->flag & LINUX_AT_REMOVEDIR) == 0)
		filemon_log_unlink(td, uap->pathname);

	return (ret);
}

static int
filemon_linux_linkat(struct thread *td, void *arg)
{
	struct linux_linkat_args *uap = arg;
	int ret;

	if ((ret = ORIG(linkat, td, uap)) == 0)
		filemon_log_link(td, uap->oldname, uap->newname);

	return (ret);
}

static int
filemon_linux_symlinkat(struct thread *td, void *arg)
{
	struct linux_symlinkat_args *uap = arg;
	int ret;

	if ((ret = ORIG(symlinkat, td, uap)) == 0)
		filemon_log_link(td, uap->oldname, uap->newname);

	return (ret);
}

#ifdef FILEMON_LINUX_LEGACY
static int
filemon_linux_open(struct thread *td, void *arg)
{
	struct linux_open_args *uap = arg;
	int ret;

	if ((ret = ORIG(open, td, uap)) == 0)
		filemon_log_open(td, uap->path,
		    filemon_linux_oflags(uap->flags), AT_FDCWD);

	return (ret);
}

static int
filemon_linux_creat(struct thread *td, void *arg)
{
	struct linux_creat_args *uap = arg;
	int ret;

	if ((ret = ORIG(creat, td, uap)) == 0)
		filemon_log_open(td, uap->path, O_WRONLY, AT_FDCWD);

	return (ret);
}

static int
filemon_linux_rename(struct thread *td, void *arg)
{
	struct linux_rename_args *uap = arg;
	int ret;

	if ((ret = ORIG(rename, td, uap)) == 0)
		filemon_log_rename(td, uap->from, uap->to);

	return (ret);
}

static int
filemon_linux_unlink(struct thread *td, void *arg)
{
	struct linux_unlink_args *uap = arg;
	int ret;

	if ((ret = ORIG(unlink, td, uap)) == 0)
		filemon_log_unlink(td, uap->path);

	return (ret);
}

static int
filemon_linux_link(struct thread *td, void *arg)
{
	struct linux_link_args *uap = arg;
	int ret;

	if ((ret = ORIG(link, td, uap)) == 0)
		filemon_log_link(td, uap->path, uap->to);

	return (ret);
}

static int
filemon_linux_symlink(struct thread *td, void *arg)
{
	struct linux_symlink_args *uap = arg;
	int ret;

	if ((ret = ORIG(symlink, td, uap)) == 0)
		filemon_log_link(td, uap->path, uap->to);

	return (ret);
}
#endif	/* FILEMON_LINUX_LEGACY */

static const struct {
	int		 num;
	sy_call_t	*hook;
} filemon_linux_hooks[] = {
	{ LSYS(chdir),		filemon_linux_chdir },
	{ LSYS(openat),		filemon_linux_openat },
	{ LSYS(renameat),	filemon_linux_renameat },
	{ LSYS(renameat2),	filemon_linux_renameat2 },
	{ LSYS(unlinkat),	filemon_linux_unlinkat },
	{ LSYS(linkat),		filemon_linux_linkat },
	{ LSYS(symlinkat),	filemon_linux_symlinkat },
#ifdef FILEMON_LINUX_LEGACY
	{ LSYS(open),		filemon_linux_open },
	{ LSYS(creat),		filemon_linux_creat },
	{ LSYS(rename),		filemon_linux_rename },
	{ LSYS(unlink),		filemon_linux_unlink },
	{ LSYS(link),		filemon_linux_link },
	{ LSYS(symlink),	filemon_linux_symlink },
#endif
};

static void
filemon_linux_install(void)
{
	u_int i;

	for (i = 0; i < nitems(filemon_linux_hooks); i++)
		filemon_linux_orig[filemon_linux_hooks[i].num] =
		    LSYSENT[filemon_linux_hooks[i].num].sy_call;
	/* The originals must be visible before any wrapper can run. */
	atomic_thread_fence_rel();
	for (i = 0; i < nitems(filemon_linux_hooks); i++)
		LSYSENT[filemon_linux_hooks[i].num].sy_call =
		    filemon_linux_hooks[i].hook;
}

static void
filemon_linux_deinstall(void)
{
	u_int i;

	for (i = 0; i < nitems(filemon_linux_hooks); i++)
		LSYSENT[filemon_linux_hooks[i].num].sy_call =
		    filemon_linux_orig[filemon_linux_hooks[i].num];
}

static int
filemon_linux_modevent(module_t mod __unused, int type, void *data __unused)
{
	int error = 0;

	switch (type) {
	case MOD_LOAD:
		filemon_linux_install();
		break;

	case MOD_UNLOAD:
		filemon_linux_deinstall();
		break;

	case MOD_QUIESCE:
		/*
		 * As with filemon(4), a thread may still be running in a
		 * wrapper.  Require forcing an unload.
		 */
		error = EBUSY;
		break;

	case MOD_SHUTDOWN:
		break;

	default:
		error = EOPNOTSUPP;
		break;
	}

	return (error);
}

static moduledata_t filemon_linux_mod = {
	__XSTRING(MODNAME),
	filemon_linux_modevent,
	NULL
};

DECLARE_MODULE(MODNAME, filemon_linux_mod, SI_SUB_EXEC, SI_ORDER_ANY);
MODULE_VERSION(MODNAME, 1);
MODULE_DEPEND(MODNAME, filemon, 1, 1, 1);
MODULE_DEPEND(MODNAME, LINUXMOD, 1, 1, 1);
