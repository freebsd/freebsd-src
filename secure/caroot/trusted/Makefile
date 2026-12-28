# Certificates which NSS knows and trusts are placed in this directory
# by `make updatecerts` and installed to /usr/share/certs/trusted,
# from which location certctl(8) will add them to the trust store.

BINDIR=		/usr/share/certs/trusted

TRUSTED_CERTS!=	(cd ${.CURDIR} && echo *.pem)

FILES+=	 ${TRUSTED_CERTS}

cleancerts: .PHONY
	@(cd ${.CURDIR} && rm -f ${TRUSTED_CERTS})

.include <bsd.prog.mk>
