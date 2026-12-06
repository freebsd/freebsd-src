PROG=	check

all: ${PROG}

${PROG}: check.c
	${CC} ${CPPFLAGS} ${CFLAGS} -std=gnu11 ${LDFLAGS} -o ${PROG} check.c

.PHONY: all clean
clean:
	rm -f ${PROG}
