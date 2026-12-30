# $NetBSD: varmod-scope.mk,v 1.2 2026/12/22 06:05:20 sjg Exp $
#
# Tests for :scope=
#

all: one two

# expect+1: all src = one two
.info all src = ${.ALLSRC:scope=all}

one two:
	@echo $@: src=${>:scope=$@}
	@echo "> all src = ${.ALLSRC:scope=all}"

all: five
two: one
three:
	@echo $@: oops=${.ALLSRC:scope=missing}

VAR = this is global scope

five: three
five: VAR = this is target local scope
	@echo $@:
	@echo "> local  VAR=${VAR}"
	@echo "> global VAR=${VAR:scope=global}"

# expect+1: all src = one two five
.info all src = ${.ALLSRC:scope=all}

