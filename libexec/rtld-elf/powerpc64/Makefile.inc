RTLD_ENTRY=	_rtld_start

# _rtld_bind_start only preserves the integer argument registers, so keep
# the C code away from the floating-point and vector ones.
CFLAGS+=	-mno-altivec -msoft-float
