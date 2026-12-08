.include <src.opts.mk>

PACKAGE=		tests

TESTSDIR=		${TESTSBASE}/sys/cam

TESTS_SUBDIRS+=		ctl

ATF_TESTS_SH+=		periph_unload

# Loading and unloading ctl(4) perturbs CAM for anything running alongside.
TEST_METADATA.periph_unload+=	is_exclusive="true"

.include <bsd.test.mk>
