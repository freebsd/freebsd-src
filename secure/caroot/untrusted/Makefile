# Certificates which NSS knows about but does not trust for whatever
# reason are placed in this directory by `make updatecerts` and
# installed to /usr/share/certs/untrusted where they serve as a signal
# to certctl(8) to leave them out of the trust store even if they are
# listed elsewhere as trusted.

BINDIR=		/usr/share/certs/untrusted

UNTRUSTED_CERTS!=	(cd ${.CURDIR} && echo *.pem)

FILES+=	 ${UNTRUSTED_CERTS}

cleancerts: .PHONY
	@(cd ${.CURDIR} && rm -f ${UNTRUSTED_CERTS})

.include <bsd.prog.mk>
