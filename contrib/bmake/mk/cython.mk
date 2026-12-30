# $Id: cython.mk,v 1.14 2026/12/04 17:55:31 sjg Exp $
#
#	@(#) Copyright (c) 2014-2026, Simon J. Gerraty
#
#	SPDX-License-Identifier: BSD-2-Clause
#
#	Please send copies of changes and bug-fixes to:
#	sjg@crufty.net
#

# allow for local customization
.-include "local.cython.mk"

# pyprefix is where python bits are
# which may not be where we want to put ours (prefix)
.if exists(/usr/pkg/include)
pyprefix ?= /usr/pkg
.endif
pyprefix ?= /usr/local

# assume we are building for host
# but allow for cross-building
PYTHON ?= python3
PYTHON_VERSION ?= ${PYTHON_TARGET_VERSION}
PY_TARGET_SPEC ?= ${PY_HOST_TARGET:U${HOST_TARGET}}

.if empty(PYTHON_VERSION)
PYTHON_VERSION != ${PYTHON} --version | sed 's,Python \([2-9]\.[0-9][0-9]*\).*,\1,'
.export PYTHON_VERSION
.endif

PYTHON_H ?= ${pyprefix}/include/python${PYTHON_VERSION}/Python.h
PYVERSION := ${PYTHON_VERSION:C,\..*,,}

CFLAGS+= -I${PYTHON_H:H}

# conf.host_target() is limited to uname -m rather than uname -p
# so we cannot assume it will always match HOST_TARGET
_HOST_MACHINE != uname -m
.if ${HOST_TARGET:M*${_HOST_MACHINE}} == ""
PY_HOST_TARGET := ${HOST_TARGET:S,${_HOST_ARCH:U${uname -p:L:sh}}$,${_HOST_MACHINE},}
.endif

COMPILE.c ?= ${CC} -c ${CFLAGS}
PICO ?= .pico

.SUFFIXES: ${PICO} .c

.c${PICO}:
	${COMPILE.c} ${PICFLAG} ${CC_PIC} ${.IMPSRC} -o ${.TARGET}

# this is what we build
.if !empty(CYTHON_MODULE_NAME)
CYTHON_MODULE = ${CYTHON_MODULE_NAME}${CYTHON_PYVERSION}.so

CYTHON_SRCS ?= ${CYTHON_MODULE_NAME}.pyx

# this is where we save generated src
CYTHON_SAVEGENDIR ?= ${.CURDIR}/gen

# set this empty if you don't want to handle multiple versions
.if !defined(CYTHON_PYVERSION)
CYTHON_PYVERSION := ${PYVERSION}
.endif

CYTHON_GENSRCS = ${CYTHON_SRCS:R:S,$,${CYTHON_PYVERSION}.c,}
SRCS += ${CYTHON_GENSRCS}

.SUFFIXES: .pyx .c .So

CYTHON ?= ${pyprefix}/bin/cython

# if we don't have cython we can use pre-generated srcs
.if empty(CYTHON) || !exists(${CYTHON})
.PATH: ${CYTHON_SAVEGENDIR}
.else

.if !empty(CYTHON_PYVERSION)
.for c in ${CYTHON_SRCS}
${c:R}${CYTHON_PYVERSION}.${c:E}: $c
	ln -sf ${.ALLSRC:M*pyx} ${.TARGET}
.endfor
.endif

.pyx.c:
	${PYTHON} ${CYTHON} ${CYTHON_FLAGS} -${PYVERSION} -o ${.TARGET} ${.IMPSRC}


save-gen: ${CYTHON_GENSRCS}
	mkdir -p ${CYTHON_SAVEGENDIR}
	cp -p ${.ALLSRC} ${CYTHON_SAVEGENDIR}

.endif

${CYTHON_MODULE}: ${SRCS:S,.c,${PICO},}
	${CC} ${CC_SHARED:U-shared} -o ${.TARGET} ${.ALLSRC:M*${PICO}} ${LDADD}

MODULE_BINDIR?= ${.CURDIR:H}/${PY_TARGET_SPEC}

build-cython-module: ${CYTHON_MODULE}

install-cython-module: ${CYTHON_MODULE}
	test -d ${DESTDIR}${MODULE_BINDIR} || \
	${INSTALL} -d ${DESTDIR}${MODULE_BINDIR}
	${INSTALL} -m 755 ${.ALLSRC} ${DESTDIR}${MODULE_BINDIR}

CLEANFILES += *${PICO} ${CYTHON_MODULE}

.endif
