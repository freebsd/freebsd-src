.PATH:	${.CURDIR:H}

GTESTS= libdevdctl_unittest

SRCS.libdevdctl_unittest+= 	event_factory.cc	\
				libdevdctl_unittest.cc	\
				event.cc exception.cc	\
				guid.cc
.undef SRCS
DPADD.libdevdctl_unittest+= ${LIBDEVDCTL}

LIBADD+=	gtest_main

WARNS?=	3
.include <bsd.test.mk>
