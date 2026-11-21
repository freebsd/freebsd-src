
.PATH: ${SRCTOP}/sys/dev/filemon

KMOD=	filemon
SRCS=	${KMOD}.c
SRCS+=	vnode_if.h

EXPORT_SYMS=	filemon_log_chdir	\
		filemon_log_link	\
		filemon_log_open	\
		filemon_log_rename	\
		filemon_log_unlink

.include <bsd.kmod.mk>
