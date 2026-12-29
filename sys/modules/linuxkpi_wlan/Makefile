.PATH:	${SRCTOP}/sys/compat/linuxkpi/common/src/80211 ${SRCTOP}/sys/compat/linuxkpi/common/src

KMOD=	linuxkpi_wlan
SRCS=	linuxkpi_80211.c \
	linuxkpi_80211_macops.c
SRCS+=	linuxkpi_80211_pm.c

# QCA ath1[12]k support.  Needs to move to generic LinuxKPI for qaic or wwan.
SRCS+=	linux_mhi.c

SRCS+=	opt_wlan.h
SRCS+=	${LINUXKPI_GENSRCS}

CFLAGS+= ${LINUXKPI_INCLUDES}

EXPORT_SYMS=	YES

.include <bsd.kmod.mk>
