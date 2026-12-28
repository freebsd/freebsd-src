.include <src.opts.mk>

PACKAGE=	tests

TESTSRC=	${SRCTOP}/contrib/netbsd-tests/kernel
.PATH:		${SRCTOP}/sys/kern

TESTSDIR=	${TESTSBASE}/sys/kern

ATF_TESTS_C+=	aslr
ATF_TESTS_C+=	basic_signal
ATF_TESTS_C+=	copy_file_range
.if ${MACHINE_ARCH} != "i386" && ${MACHINE_ARCH} != "powerpc"
# No support for atomic_load_64 on i386 or (32-bit) powerpc
ATF_TESTS_C+=	kcov
.endif
ATF_TESTS_C+=	kern_copyin
ATF_TESTS_C+=	kern_descrip_test
# One test modifies the maxfiles limit, which can cause spurious test failures.
TEST_METADATA.kern_descrip_test+= is_exclusive="true"
.if ${MACHINE_ARCH:M*64*}
# Don't build kexec tests for 32-bit archs
ATF_TESTS_C+=	kexec_test
# Stages a kernel image, which is global state.
TEST_METADATA.kexec_test+= is_exclusive="true"
.endif
PLAIN_TESTS_C+=	execve_overflow
ATF_TESTS_C+=	exterr_test
ATF_TESTS_C+=	fdgrowtable_test
ATF_TESTS_C+=	getdirentries_test
ATF_TESTS_C+=	jail_lookup_root
ATF_TESTS_C+=	jail_thread
ATF_TESTS_C+=	jaildesc
ATF_TESTS_C+=	jail_jid_index
TEST_METADATA.jail_jid_index+=	is_exclusive="true"
ATF_TESTS_C+=	inotify_test
ATF_TESTS_C+=	kill_zombie
.if ${MK_OPENSSL} != "no"
ATF_TESTS_C+=	ktls_test
ATF_TESTS_C+=	ssl_sendfile
.endif
ATF_TESTS_C+=	ktrace_test
ATF_TESTS_C+=	listener_wakeup
ATF_TESTS_C+=	module_test
ATF_TESTS_C+=	pdrfork
ATF_TESTS_C+=	pdwait
ATF_TESTS_C+=	prace
ATF_TESTS_C+=	procdesc
ATF_TESTS_C+=	ptrace_test
TEST_METADATA.ptrace_test+=		timeout="15"
ATF_TESTS_C+=	reaper
ATF_TESTS_C+=	resolve_beneath_test
ATF_TESTS_C+=	sched_affinity
ATF_TESTS_C+=	shutdown_dgram
ATF_TESTS_C+=	sigaltstack
.if ${MACHINE_ARCH:Mpowerpc64*} != ""
ATF_TESTS_C+=	sigreturn_fpregs
SRCS.sigreturn_fpregs=	sigreturn_fpregs.c sigreturn_fpregs_ppc64.S
LIBADD.sigreturn_fpregs+=	pthread
TEST_METADATA.sigreturn_fpregs+=	is_exclusive="true"
.endif
ATF_TESTS_C+=	sigwait
ATF_TESTS_C+=	socket_accept
ATF_TESTS_C+=	socket_accf
ATF_TESTS_C+=	socket_msg_trunc
ATF_TESTS_C+=	socket_msg_waitall
ATF_TESTS_C+=	socket_splice
ATF_TESTS_C+=	stop_sleep
TEST_METADATA.sigwait+=	is_exclusive="true"
.if ${MACHINE_ARCH} != "i386" && ${MACHINE_ARCH:Mpowerpc*} == ""
ATF_TESTS_C+=	subr_physmem_test
.endif
ATF_TESTS_C+=	subr_unit
ATF_TESTS_C+=	sysctl_kern_proc
ATF_TESTS_C+=	sys_getrandom
ATF_TESTS_C+=	timerfd
LIBADD.timerfd+=	pthread
# One test modifies the system time.
TEST_METADATA.timerfd+=	is_exclusive="true"
ATF_TESTS_C+=	tty_pts
ATF_TESTS_C+=	umtx_suspend
LIBADD.umtx_suspend+=	pthread
# debug.umtx.umtx_pi_allocated counts PI states of all processes.
TEST_METADATA.umtx_suspend+=	is_exclusive="true"
ATF_TESTS_C+=	unix_connectat
ATF_TESTS_C+=	unix_dgram
ATF_TESTS_C+=	unix_passfd_dgram
TEST_METADATA.unix_passfd_dgram+=	is_exclusive="true"
ATF_TESTS_C+=	unix_passfd_stream
TEST_METADATA.unix_passfd_stream+=	is_exclusive="true"
ATF_TESTS_C+=	unix_seqpacket_test
TEST_METADATA.unix_seqpacket_test+=	timeout="15"
ATF_TESTS_C+=	unix_stream
ATF_TESTS_C+=	waitpid_nohang
ATF_TESTS_C+=	pdeathsig
ATF_TESTS_C+=	sigsys
TEST_METADATA.sigsys+=	is_exclusive="true"
.if ${MACHINE_ARCH:M*64*}
ATF_TESTS_C+=	vn_io_fault1
.endif

ATF_TESTS_SH+=	binmisc_test
# Entries apply to every exec on the system, and one test fills the table.
TEST_METADATA.binmisc_test+=	is_exclusive="true"
ATF_TESTS_SH+=	coredump_phnum_test
ATF_TESTS_SH+=	logsigexit_test
ATF_TESTS_SH+=	jailmeta
ATF_TESTS_SH+=	sonewconn_overflow
TEST_METADATA.sonewconn_overflow+=	required_programs="python"
TEST_METADATA.sonewconn_overflow+=	required_user="root"
TEST_METADATA.sonewconn_overflow+=	is_exclusive="true"
ATF_TESTS_SH+=	sendfile_test
ATF_TESTS_SH+=	sysctl_security_jail_children

${PACKAGE}FILES+=	sonewconn_overflow.py
${PACKAGE}FILESMODE_sonewconn_overflow.py=0555

BINDIR=		${TESTSDIR}
PROGS+=		binmisc_helper
PROGS+=		coredump_phnum_helper
PROGS+=		pdeathsig_helper

CFLAGS.aslr+=				-I${SRCTOP}/tests
LIBADD.aslr+=				util
LIBADD.copy_file_range+=		md
LIBADD.jail_lookup_root+=		jail util
LIBADD.jail_thread+=			jail pthread
LIBADD.jail_jid_index+=			jail util
LIBADD.jaildesc+=			kvm pthread
LIBADD.ssl_sendfile+=			pthread crypto ssl
CFLAGS.sys_getrandom+=			-I${SRCTOP}/sys/contrib/zstd/lib
LIBADD.sys_getrandom+=			zstd
LIBADD.sys_getrandom+=			c
LIBADD.sys_getrandom+=			pthread
LIBADD.ptrace_test+=			pthread
LIBADD.unix_connectat+=			util
LIBADD.unix_seqpacket_test+=		pthread
LIBADD.inotify_test+=			util
LIBADD.kcov+=				pthread
CFLAGS.ktls_test+=			-DOPENSSL_API_COMPAT=0x10100000L
LIBADD.ktls_test+=			crypto util
LIBADD.listener_wakeup+=		pthread
LIBADD.procdesc+=			kvm pthread
LIBADD.shutdown_dgram+=			pthread
LIBADD.socket_msg_waitall+=		pthread
LIBADD.socket_splice+=			pthread
LIBADD.fdgrowtable_test+=		util pthread kvm procstat
LIBADD.sigwait+=			rt
LIBADD.ktrace_test+=			sysdecode
LIBADD.unix_passfd_dgram+=		jail
LIBADD.unix_passfd_stream+=		jail
LIBADD.unix_stream+=			pthread

NETBSD_ATF_TESTS_C+=	lockf_test
NETBSD_ATF_TESTS_C+=	mqueue_test
NETBSD_ATF_TESTS_C+=	sysv_test

CFLAGS.mqueue_test+=	-I${SRCTOP}/tests
LIBADD.mqueue_test+=	rt
LIBADD.tty_pts+=	util
TEST_METADATA.mqueue_test+=	required_kmods="mqueuefs"

CFLAGS.subr_physmem.c+=	-D_WANT_FREEBSD_BITSET
SRCS.subr_physmem_test+= subr_physmem_test.c subr_physmem.c

# subr_unit.c contains functions whose prototypes lie in headers that cannot be
# included in userland.  But as far as subr_unit goes, they're effectively
# static.  So it's ok to disable -Wmissing-prototypes for this program.
CFLAGS.subr_unit.c+=	-Wno-missing-prototypes
CFLAGS.subr_unit.c+=	-DATF_TESTS

CFLAGS.exterr_test+=	-I${SRCTOP}/tests
CFLAGS.pdwait+=		-I${SRCTOP}/tests
CFLAGS.procdesc+=	-I${SRCTOP}/tests
CFLAGS.ptrace_test+=	-I${SRCTOP}/tests

WARNS?=	3

TESTS_SUBDIRS+=	acct
TESTS_SUBDIRS+=	execve
TESTS_SUBDIRS+=	pipe
TESTS_SUBDIRS+=	tty

.include <netbsd-tests.test.mk>

.include <bsd.test.mk>
