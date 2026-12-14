PACKAGE=	tests

TESTSDIR=		${TESTSBASE}/sys/vfs

ATF_TESTS_C+=	lookup_cap_dotdot
CFLAGS.lookup_cap_dotdot.c+=	-I${SRCTOP}/tests

ATF_TESTS_C+=	nmount_check_fsid
CFLAGS.nmount_check_fsid.c+=	-I${SRCTOP}/tests
LIBADD.nmount_check_fsid+=	util

ATF_TESTS_C+=	rename_exchange

ATF_TESTS_SH+=	abi_root_symlink
ATF_TESTS_SH+=	mount_device_gone
# The md(4) unit of a destroyed device can be reused while the file system
# is still mounted.  Run alone, so that no other test gets such a unit: for
# one, newfs_msdos(8) refuses a device that is in the mount table.
TEST_METADATA.mount_device_gone+=	is_exclusive=true
ATF_TESTS_SH+=	mount_exclusive
ATF_TESTS_SH+=	mount_update_device_gone
TEST_METADATA.mount_update_device_gone+=	is_exclusive=true

#ATF_TESTS_SH+=	lookup_test

TAP_TESTS_SH+=	trailing_slash

.include <bsd.test.mk>
