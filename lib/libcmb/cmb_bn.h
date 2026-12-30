/*
 * Copyright (c) 2002-2026 Devin Teske <dteske@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef _CMB_BN_H_
#define _CMB_BN_H_

#include <cmb.h>
#include <openssl/bn.h>
#include <openssl/crypto.h>

/*
 * Macro for defining BIGNUM call-back functions/pointers
 */
#define CMB_ACTION_BN(x) \
    int x(struct cmb_config *config, BIGNUM *seq, uint32_t n_items, \
        char *items[])

__BEGIN_DECLS
int		cmb_bn(struct cmb_config *_config, uint32_t _n_items,
		    char *_items[]);
BIGNUM *	cmb_count_bn(struct cmb_config *_config, uint32_t _n_items);
int		cmb_print_bn(struct cmb_config *_config, BIGNUM *_seq,
		    uint32_t _n_items, char *_items[]);
CMB_ACTION_BN(cmb_add_bn);
CMB_ACTION_BN(cmb_sub_bn);
CMB_ACTION_BN(cmb_mul_bn);
CMB_ACTION_BN(cmb_div_bn);
CMB_ACTION_BN(cmb_add_find_bn);
CMB_ACTION_BN(cmb_sub_find_bn);
CMB_ACTION_BN(cmb_mul_find_bn);
CMB_ACTION_BN(cmb_div_find_bn);

static inline int
cmb_print_seq_bn(BIGNUM *seq)
{
	char *seq_str;

	if ((seq_str = BN_bn2dec(seq)) == NULL) {
		errno = ENOMEM;
		return (-1);
	}
	printf("%s ", seq_str);
	OPENSSL_free(seq_str);
	return (0);
}
__END_DECLS

/*
 * BIGNUM transformations
 */
#define CMB_TRANSFORM_OP_BN(op, x) \
	CMB_TRANSFORM_EQ(total op ld, op, x, BIGNUM *, cmb_print_seq_bn)
#define CMB_TRANSFORM_FN_BN(op, fn, x) \
	CMB_TRANSFORM_EQ(fn(total, ld), op, x, BIGNUM *, cmb_print_seq_bn)

#define CMB_TRANSFORM_OP_FIND_BN(op, x) \
	CMB_TRANSFORM_EQ_FIND(total op ld, op, x, BIGNUM *, cmb_print_seq_bn)
#define CMB_TRANSFORM_FN_FIND_BN(op, fn, x) \
	CMB_TRANSFORM_EQ_FIND(fn(total, ld), op, x, BIGNUM *, cmb_print_seq_bn)

/*
 * Example BIGNUM transformations
 */
#if 0
CMB_TRANSFORM_OP_BN(+, cmb_add_bn);		/* creates cmb_add_bn() */
CMB_TRANSFORM_FN_BN(/, div, cmb_div_bn);	/* creates cmb_div_bn() */
CMB_TRANSFORM_OP_FIND_BN(+, cmb_add_find_bn);	/* creates cmb_add_find_bn() */
CMB_TRANSFORM_FN_FIND_BN(/, div, cmb_div_find_bn);
#endif

#endif /* !_CMB_BN_H_ */
