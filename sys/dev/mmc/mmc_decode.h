/*
 * Copyright (c) 2006 Bernd Walter.  All rights reserved.
 * Copyright (c) 2006 M. Warner Losh <imp@FreeBSD.org>
 * Copyright (c) 2017 Marius Strobl <marius@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef DEV_MMC_MMC_DECODE_H
#define	DEV_MMC_MMC_DECODE_H

#include <sys/types.h>

struct mmc_cid;
struct mmc_csd;
struct mmc_scr;

uint32_t mmc_get_bits(uint32_t *bits, int bit_len, int start, int size);

void	mmc_decode_cid_mmc(uint32_t *raw_cid, struct mmc_cid *cid,
	    bool is_4_41p);
void	mmc_decode_cid_sd(uint32_t *raw_cid, struct mmc_cid *cid);
void	mmc_decode_csd_mmc(uint32_t *raw_csd, struct mmc_csd *csd);
int	mmc_decode_csd_sd(uint32_t *raw_csd, struct mmc_csd *csd);
void	mmc_app_decode_scr(uint32_t *raw_scr, struct mmc_scr *scr);
void	mmc_format_card_id(char *id, size_t idlen, char *sn, size_t snlen,
	    const struct mmc_cid *cid, bool is_mmc, bool high_cap);

#endif /* DEV_MMC_MMC_DECODE_H */
