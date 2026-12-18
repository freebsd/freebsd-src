.PATH: ${SRCTOP}/sys/dev/ir

KMOD=	ir
SRCS=	ir.c ir_decode.c ir_keymap.c
SRCS+=	bus_if.h device_if.h opt_evdev.h opt_kbd.h

.include <bsd.kmod.mk>
