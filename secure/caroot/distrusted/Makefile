# This directory is for certificates which NSS either trusts or
# doesn't know about but which we distrust.  They are installed in the
# same location as certificates from the untrusted directory and serve
# the same purpose, but will never be removed by `make updatecerts`.

BINDIR=		/usr/share/certs/untrusted

DISTRUSTED_CERTS!=	(cd ${.CURDIR} && echo *.pem)

FILES+=	 ${DISTRUSTED_CERTS}

cleancerts: .PHONY

.include <bsd.prog.mk>
