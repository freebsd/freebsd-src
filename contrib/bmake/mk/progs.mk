# $Id: progs.mk,v 1.22 2026/11/04 23:44:09 sjg Exp $
#
#	@(#) Copyright (c) 2006, Simon J. Gerraty
#
#	SPDX-License-Identifier: BSD-2-Clause
#
#	Please send copies of changes and bug-fixes to:
#	sjg@crufty.net
#

.MAIN: all

# allow debug per RELDIR and/or per PROG
.if ${DEBUG_PROGS:Uno:@m@${RELDIR:M$m}${PROG:Undef:M$m}@} != ""
_debug.progs = 1
.else
_debug.progs = 0
.endif

.-include <local.progs.mk>

.if defined(PROGS) || defined(PROGS_CXX)
# we really only use PROGS below...
PROGS += ${PROGS_CXX:U}

# allow us to know which SRCS are common
_save_srcs :=    ${SRCS:U}

.ifndef PROG
# They may have asked us to build just one
.for t in ${PROGS}
.if make($t)
PROG ?= $t
.endif
.endfor
.endif

.if defined(PROG)
# just one of many
PROG_OVERRIDE_VARS += \
	BINDIR \
	BINGRP \
	BINMODE \
	BINOWN \
	CSTD \
	CXXSTD \
	DPSRCS \
	MAN \
	MK_ASAN \
	MK_UBSAN \
	MK_WERROR \
	NO_SHARED \
	PROGNAME \
	STRIP \
	WARNINGS_SET \
	WARNS \

PROG_VARS += \
	${PROG_OVERRIDE_VARS} \
	DEBUG_FLAGS \
	DPADD \
	DPLIBS \
	INTERNALPROG \
	LDADD \
	LIBADD \
	LINKS \
	MLINKS \

.ifndef SYS_OS_MK
# assume we are not using init.mk, otherwise
# we need to avoid overlap with its
# QUALIFIED_VAR_LIST which includes these and its
# VAR_QUALIFIER_LIST includes .TARGET which
# would match PROG
PROG_VARS += \
	CFLAGS \
	COPTS \
	CPPFLAGS \
	CXXFLAGS \
	LDFLAGS \
	SRCS \

.endif

.for v in ${PROG_VARS:O:u}
.if empty(${PROG_OVERRIDE_VARS:M$v})
.if defined(${v}.${PROG})
$v += ${${v}.${PROG}}
.elif defined(${v}_${PROG})
$v += ${${v}_${PROG}}
.endif
.else
.if defined(${v}.${PROG})
$v = ${${v}.${PROG}}
.elif defined(${v}_${PROG})
$v = ${${v}_${PROG}}
.endif
$v ?=
.endif
.endfor

.if ${MK_DIRDEPS_BUILD:U${MK_META_MODE:Uno}} == "yes"
# Leave updating the Makefile.depend to the parent.
UPDATE_DEPENDFILE = NO

# Record our meta files for the parent to use.
CLEANFILES += ${PROG}.meta_files
${PROG}.meta_files: .NOMETA $${.MAKE.META.CREATED} ${_this}
	@echo "Updating ${.TARGET}: ${.OODATE:T:[1..8]}"
	@echo ${.MAKE.META.FILES} > ${.TARGET}

.if !defined(_SKIP_BUILD)
.END: ${PROG}.meta_files
.endif
.endif	# ${MK_DIRDEPS_BUILD} == "yes"

# prog.mk will do the rest
.else # !defined(PROG)
.if !defined(_SKIP_BUILD)
all: ${PROGS}
.endif

META_XTRAS += ${cat ${PROGS:S/$/*.meta_files/} 2>/dev/null || true:L:sh}
# the above does no use unless we pass it on to gendirdeps.mk
GENDIRDEPS_ENV += META_XTRAS='${META_XTRAS}'
.if ${_debug.progs}
.info ${PROG}: META_XTRAS='${META_XTRAS:T}'
.endif

.if ${MK_STAGING} != "no" && !empty(PROGS)
# Stage from parent while respecting PROGNAME and BINDIR overrides.
.for _prog in ${PROGS}
STAGE_DIR.prog.${_prog} = ${STAGE_OBJTOP}${BINDIR.${_prog}:UBINDIR_${_prog}:U${BINDIR}}
STAGE_AS_SETS += prog.${_prog}
STAGE_AS_prog.${_prog} = ${PROGNAME.${_prog}:UPROGNAME_${_prog}:U${_prog}}
stage_as.prog.${_prog}: ${_prog}
.endfor
.endif	# ${MK_STAGING} != "no" && !empty(PROGS)
.endif
.endif	# PROGS || PROGS_CXX

# These are handled by the main make process.
.ifdef _RECURSING_PROGS
MK_STAGING = no

_PROGS_GLOBAL_VARS = \
	CLEANDIRS \
	CLEANFILES \
	CONFGROUPS \
	DIRS \
	FILESGROUPS \
	INCSGROUPS \
	SCRIPTS \

.for v in ${_PROGS_GLOBAL_VARS}
$v =
.endfor
.endif

# handle being called [bsd.]progs.mk
.include <${.PARSEFILE:S,progs,prog,}>

.if !defined(_SKIP_BUILD)
# Find common sources among the PROGS to depend on them before building
# anything.  This allows parallelization without them each fighting over
# the same objects.
#
# There are 3 cases to consider.
# 1. No common sources.
#         SRCS=
#         SRCS.prog1= prog1.c
#         SRCS.prog2= prog2.c
# 2. Common sources in all SRCS.$prog.
#         SRCS=
#         SRCS.prog1= prog1.c common.c
#         SRCS.prog2= prog2.c common.c
# 3. Common sources in SRCS.
#         SRCS= common.c
#         SRCS.prog1= prog1.c
#         SRCS.prog2= prog2.c
# The intent is:
# a. Only build common objects in the parent make before recursing.
# b. When recursing only build non-common objects.
# c. When recursing disable meta mode for common objects so they are not
#    inspected.
#
# XXX #c seems dangerous, the issue is different CFLAGS, but that argues
# that the object is *not* common, rather that a variant .o should be
# built - to be fixed.
#
# _PROGS_COMMON_SRCS is expected to only contain common sources both
# in the parent and when recursing.
_PROGS_COMMON_SRCS := ${DPSRCS:U} ${_save_srcs}
_PROGS_ALL_SRCS := ${_save_srcs}
.for p in ${PROGS}
.for s in ${SRCS.${p}}
.if ${_PROGS_ALL_SRCS:M${s}} && !${_PROGS_COMMON_SRCS:M${s}}
_PROGS_COMMON_SRCS +=	${s}
.else
_PROGS_ALL_SRCS +=	${s}
.endif
.endfor
.endfor
.if !empty(_PROGS_COMMON_SRCS)
_PROGS_COMMON_OBJS =	${_PROGS_COMMON_SRCS:M*.[dhly]}
.if !empty(_PROGS_COMMON_SRCS:N*.[dhly])
OBJS_SRCS_FILTER ?= R
OBJ_EXT ?= o
_PROGS_COMMON_OBJS +=	${_PROGS_COMMON_SRCS:N*.[dhly]:${OBJS_SRCS_FILTER:ts:}:S/$/.${OBJ_EXT}/g}
.endif
.endif

# When recursing, ensure common sources are not rebuilt in META_MODE.
# XXX this is a hack, if a "common" source needs to be built different
# per PROG, it is not common - more work needed.
.if defined(_RECURSING_PROGS) && !empty(_PROGS_COMMON_OBJS) && \
    !empty(.MAKE.MODE:Mmeta)
.if ${_debug.progs}
.info ${PROG}: NOMETA: ${_PROGS_COMMON_OBJS}
.endif
${_PROGS_COMMON_OBJS}: .NOMETA
.endif
.endif
.undef _save_srcs

.if !empty(PROGS) && !defined(_RECURSING_PROGS) && !defined(PROG)
# tell progs.mk we might want to install things
PROGS_TARGETS += checkdpadd clean depend install
# Only handle removing depend files from the main process.
_PROG_MK.cleandir =	CLEANDEPENDFILES= CLEANDEPENDDIRS=
_PROG_MK.cleanobj =	CLEANDEPENDFILES= CLEANDEPENDDIRS=
# Only recurse on these if there is no objdir, meaning a normal
# 'clean' gets ran via the target defined in bsd.obj.mk.
# Same check from cleanobj: in bsd.obj.mk
CANONICALOBJDIR ?= ${.OBJDIR}
.if ${CANONICALOBJDIR} == ${.CURDIR} || !exists(${CANONICALOBJDIR}/)
PROGS_TARGETS +=	cleandir cleanobj
.endif

.for p in ${PROGS}
.if defined(PROGS_CXX) && !empty(PROGS_CXX:M$p)
# prog.mk may need to know this
x.$p = PROG_CXX=$p
.endif

# Main PROG target
$p ${p}_p: .MAKE ${_PROGS_COMMON_OBJS}
	(cd ${.CURDIR} && \
	    DEPENDFILE=.depend.$p \
	    NO_SUBDIR=1 ${MAKE} -f ${MAKEFILE} _RECURSING_PROGS=t \
	    PROG=$p ${x.$p} -DWITHOUT_META_STATS)

# Pseudo targets for PROG, such as 'install'.
.for t in ${PROGS_TARGETS:O:u}
$p.$t: .MAKE ${_PROGS_COMMON_OBJS}
	(cd ${.CURDIR} && \
	    DEPENDFILE=.depend.$p \
	    NO_SUBDIR=1 ${MAKE} -f ${MAKEFILE} _RECURSING_PROGS=t \
	    ${_PROG_MK.${t}} PROG=$p ${x.$p} ${@:E} -DWITHOUT_META_STATS)
.endfor
.ORDER: installdirs $p.install
.endfor

# Depend main pseudo targets on all PROG.pseudo targets too.
.for t in ${PROGS_TARGETS:O:u}
.if make(${t})
$t: ${PROGS:%=%.$t}
.endif
.endfor

.if ${.MAKE.LEVEL} > 0
.if target(_reldir_finish) && !defined(WITHOUT_META_STATS)
.END: _reldir_finish
.ERROR: _reldir_failed
.endif
.endif

.endif	# !empty(PROGS) && !defined(_RECURSING_PROGS) && !defined(PROG)
