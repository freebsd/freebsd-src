#
# SPDX-License-Identifier: BSD-2-Clause
#
# Copyright 2026 The FreeBSD Foundation
#
# This software were developed by
# Konstantin Belousov <kib@FreeBSD.org> under sponsorship from
# the FreeBSD Foundation.
#

hermetic_head()
{
	atf_set "descr" "Check libsys self-sufficiency"
}

hermetic_body()
{
	atf_check env LD_BIND_NOW=1 $(atf_get_srcdir)/hermetic
}

atf_init_test_cases()
{
	atf_add_test_case hermetic
}
