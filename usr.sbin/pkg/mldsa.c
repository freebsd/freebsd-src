/*
 * Copyright (c) 2026 Gordon Tetlow <gordon@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * ML-DSA-87 signature verification, matching the "mldsa" signer in pkg(8).
 *
 * As with the rsa signer, the signed message is the hex encoding of the
 * file's digest (SHA-512 here) rather than the raw digest or the file itself,
 * so that repositories signed by a local key and by signing_command verify
 * the same way.
 */

#include <sys/param.h>
#include <sys/types.h>

#include <err.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include "pkg.h"
#include "hash.h"

#if OPENSSL_VERSION_NUMBER >= 0x30500000L

#define	MLDSA_ALG	"ML-DSA-87"

static EVP_PKEY *
load_public_key_file(const char *file)
{
	EVP_PKEY *pkey;
	BIO *bp;
	char errbuf[1024];

	bp = BIO_new_file(file, "r");
	if (bp == NULL) {
		warnx("Unable to read %s", file);
		return (NULL);
	}

	if ((pkey = PEM_read_bio_PUBKEY(bp, NULL, NULL, NULL)) == NULL)
		warnx("%s", ERR_error_string(ERR_get_error(), errbuf));

	BIO_free(bp);

	return (pkey);
}

static EVP_PKEY *
load_public_key_buf(const unsigned char *cert, int certlen)
{
	EVP_PKEY *pkey;
	BIO *bp;
	char errbuf[1024];

	bp = BIO_new_mem_buf(cert, certlen);
	if (bp == NULL) {
		warnx("%s", ERR_error_string(ERR_get_error(), errbuf));
		return (NULL);
	}

	if ((pkey = PEM_read_bio_PUBKEY(bp, NULL, NULL, NULL)) == NULL)
		warnx("%s", ERR_error_string(ERR_get_error(), errbuf));

	BIO_free(bp);

	return (pkey);
}

static bool
mldsa_verify_data(const struct pkgsign_ctx *ctx __unused,
    const char *data, size_t datasz, const char *sigfile,
    const unsigned char *key, int keylen, unsigned char *sig, int siglen)
{
	EVP_PKEY *pkey;
	EVP_PKEY_CTX *pctx;
	EVP_SIGNATURE *sig_alg;
	char errbuf[1024];
	bool ret;

	pctx = NULL;
	sig_alg = NULL;
	ret = false;

	if (sigfile != NULL)
		pkey = load_public_key_file(sigfile);
	else
		pkey = load_public_key_buf(key, keylen);
	if (pkey == NULL) {
		warnx("Error reading public key");
		goto cleanup;
	}

	if ((pctx = EVP_PKEY_CTX_new_from_pkey(NULL, pkey, NULL)) == NULL) {
		warnx("%s", ERR_error_string(ERR_get_error(), errbuf));
		goto error;
	}

	/*
	 * Fetching the specific algorithm ensures that the key really is an
	 * ML-DSA-87 key; any other key type fails to initialize.
	 */
	if ((sig_alg = EVP_SIGNATURE_fetch(NULL, MLDSA_ALG, NULL)) == NULL) {
		warnx("%s", ERR_error_string(ERR_get_error(), errbuf));
		goto error;
	}

	if (EVP_PKEY_verify_message_init(pctx, sig_alg, NULL) != 1) {
		warnx("%s", ERR_error_string(ERR_get_error(), errbuf));
		goto error;
	}

	if (EVP_PKEY_verify(pctx, sig, siglen,
	    (const unsigned char *)data, datasz) != 1) {
		warnx("%s", ERR_error_string(ERR_get_error(), errbuf));
		goto error;
	}

	ret = true;
	printf("done\n");
	goto cleanup;

error:
	printf("failed\n");

cleanup:
	EVP_SIGNATURE_free(sig_alg);
	EVP_PKEY_CTX_free(pctx);
	EVP_PKEY_free(pkey);

	return (ret);
}

static bool
mldsa_verify_cert(const struct pkgsign_ctx *ctx, int fd,
    const char *sigfile, const unsigned char *key, int keylen,
    unsigned char *sig, int siglen)
{
	char *sha512;
	bool ret;

	if (lseek(fd, 0, SEEK_SET) == -1) {
		warn("lseek");
		return (false);
	}
	if ((sha512 = sha512_fd(fd)) == NULL) {
		warnx("Error creating SHA512 hash for package");
		return (false);
	}

	ret = mldsa_verify_data(ctx, sha512, strlen(sha512), sigfile, key,
	    keylen, sig, siglen);
	free(sha512);

	return (ret);
}

const struct pkgsign_ops pkgsign_mldsa = {
	.pkgsign_verify_cert = mldsa_verify_cert,
	.pkgsign_verify_data = mldsa_verify_data,
};

#endif	/* OPENSSL_VERSION_NUMBER >= 0x30500000L */
