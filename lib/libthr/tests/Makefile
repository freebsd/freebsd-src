PACKAGE=	tests

WARNS?=		3

TESTSRC=	${SRCTOP}/contrib/netbsd-tests/lib/libpthread

NETBSD_ATF_TESTS_C=	barrier_test
NETBSD_ATF_TESTS_C+=	cond_test
NETBSD_ATF_TESTS_C+=	condwait_test
NETBSD_ATF_TESTS_C+=	detach_test
NETBSD_ATF_TESTS_C+=	equal_test
NETBSD_ATF_TESTS_C+=	fork_test
NETBSD_ATF_TESTS_C+=	fpu_test
NETBSD_ATF_TESTS_C+=	join_test
NETBSD_ATF_TESTS_C+=	kill_test
NETBSD_ATF_TESTS_C+=	mutex_test
NETBSD_ATF_TESTS_C+=	name_test
NETBSD_ATF_TESTS_C+=	once_test
NETBSD_ATF_TESTS_C+=	preempt_test
NETBSD_ATF_TESTS_C+=	rwlock_test
NETBSD_ATF_TESTS_C+=	sem_test
NETBSD_ATF_TESTS_C+=	sigmask_test
NETBSD_ATF_TESTS_C+=	sigsuspend_test
NETBSD_ATF_TESTS_C+=	siglongjmp_test
NETBSD_ATF_TESTS_C+=	sleep_test
.if ${MACHINE_CPUARCH} != "aarch64" # ARM64TODO: Missing makecontext
NETBSD_ATF_TESTS_C+=	swapcontext_test
.endif
NETBSD_ATF_TESTS_C+=	timedmutex_test

NETBSD_ATF_TESTS_SH=	atexit_test
NETBSD_ATF_TESTS_SH+=	cancel_test
NETBSD_ATF_TESTS_SH+=	exit_test
NETBSD_ATF_TESTS_SH+=	resolv_test

ATF_TESTS_C+=		atfork_test
ATF_TESTS_C+=		umtx_op_test
ATF_TESTS_C+=		pthread_sigqueue_test
ATF_TESTS_C+=		pthread_tryjoin_test
ATF_TESTS_C+=		pthread_query_test
ATF_TESTS_C+=		pthread_mutex_clocklock_test
ATF_TESTS_C+=		pthread_mutex_prioceiling_test
ATF_TESTS_C+=		pthread_rwlock_clocklock_test

LIBADD+=		pthread
LIBADD.fpu_test+=	m
LIBADD.pthread_tryjoin_test+=	kvm
LIBADD.sem_test+=	rt

BINDIR=		${TESTSDIR}

PROGS=		h_atexit
PROGS+=		h_cancel
PROGS+=		h_exit
PROGS+=		h_resolv

${PACKAGE}FILES+=		d_mach

TESTS_SUBDIRS=		dlopen

.include <netbsd-tests.test.mk>

CFLAGS.condwait_test+=	-I${SRCTOP}/contrib/netbsd-tests/lib/libc/gen

.include <bsd.test.mk>
