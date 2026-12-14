#
# Copyright (c) 2026 Dag-Erling Smørgrav
#
# SPDX-License-Identifier: BSD-2-Clause
#

: ${LOCALBASE:=$(sysctl -n user.localbase)}
: ${LOCALBASE:=/usr/local}
pkg7=$(command -pv pkg)
pkg8=${LOCALBASE}/sbin/pkg

pkg_prepare()
{
	atf_check test -x "${pkg7}"
	atf_check test -x "${pkg8}"
	atf_check test ! "${pkg7}" -ef "${pkg8}"
}

pkg_prepare_pkg()
{
	# Create a fake pkg package containing a fake pkg and a real
	# pkg-static
	atf_check mkdir -p pkg${LOCALBASE}/sbin
	PKGVER=23.19
	atf_check -o save:pkg/pkg.ucl cat <<EOF
name: pkg
origin: ports-mgmt/pkg
version: "${PKGVER}"
maintainer: test
categories: [ports-mgmt]
comment: test pkg
www: http://ci.freebsd.org/
prefix: ${LOCALBASE}
abi: "$("${pkg8}" config abi)"
desc: <<EOD
This is a fake pkg package for test purposes
EOD
EOF
	atf_check -o save:pkg${LOCALBASE}/sbin/pkg cat <<'EOF'
#!/bin/sh
while getopts ":Nr:" opt; do
    case $opt in
    N) echo "${0##*/}: 1 packages installed" >&2 ;;
    r) ;;
    '?') OPTIND=$((OPTIND - 1)); break ;;
    esac
done
shift $((OPTIND - 1))
for arg; do
    case $arg in
    --version) echo 1.2.3 ;;
    esac
done
EOF
	atf_check install "${pkg8}-static" pkg${LOCALBASE}/sbin
	atf_check -o save:pkg/pkg.plist cat <<EOF
@(root,wheel,755,) ${LOCALBASE}/sbin/pkg
@(root,wheel,755,) ${LOCALBASE}/sbin/pkg-static
EOF
	atf_check -o ignore "${pkg8}" create -l fast \
	    -o repo -m pkg/pkg.ucl -p pkg/pkg.plist -r pkg
	PKGFILE=repo/pkg-${PKGVER}.pkg

	# Create a package repository containing our pkg
	atf_check -o match:'repository in repo' pkg repo repo

	# Create a pkg repo configuration pointing to our repo
	export REPOS_DIR="${PWD}/conf"
	atf_check mkdir "${REPOS_DIR}"
	atf_check -o save:"${REPOS_DIR}"/repo.conf cat <<EOF
repo: { url: file://${PWD}/repo, enabled: true }
EOF
}

pkg_prepare_root()
{
	# Create our root / jail and jail configuration
	export ROOT="root"
	JNAME="j$$"
	atf_check mkdir -p "${ROOT}"/dev "${ROOT}"/etc "${ROOT}"/bin "${ROOT}"/usr/bin
	atf_check install -m 0755 /rescue/sh "${ROOT}"/bin
	atf_check install -m 0755 /usr/bin/uname "${ROOT}"/usr/bin
	atf_check -o save:jail.conf cat <<EOF
${JNAME} { mount.devfs; path="${PWD}/${ROOT}"; persist; }
EOF

	# Make our fake pkg package available within our root
	atf_check ln ${PKGFILE} root
}

atf_test_case activation
activation_head()
{
	atf_set descr "Activation test without jail or root"
	atf_set require.files "/rescue/sh /usr/bin/uname"
	atf_set require.progs "pkg ${pkg8}"
}
activation_body()
{
	pkg_prepare

	atf_check -e save:N7 "${pkg7}" -N
	atf_check -e save:N8 "${pkg8}" -N
	atf_check cmp N7 N8
	atf_check -o match:"packages installed" cat N7
	atf_check -o save:v7 "${pkg7}" --version
	atf_check -o save:v8 "${pkg8}" --version
	atf_check cmp v7 v8
	atf_check -o match:"^[0-9]+(\.[0-9]+)+$" cat v7
}

atf_test_case activation_jail cleanup
activation_jail_head()
{
	atf_set descr "Activation test with jail"
	atf_set require.user "root"
	atf_set require.files "/rescue/sh /usr/bin/uname"
	atf_set require.progs "pkg ${pkg8}"
}
activation_jail_body()
{
	pkg_prepare
	pkg_prepare_pkg
	pkg_prepare_root

	# An empty jail is not bootstrapped
	atf_check jail -f jail.conf -qc "${JNAME}"
	atf_check -s exit:1 -e match:"pkg is not installed" \
	    "${pkg7}" -j "${JNAME}" -N

	# Install fake pkg in our jail
	atf_check "${pkg8}" -r "${ROOT}" install -qy pkg

	# Try again
	atf_check -e inline:"pkg: 1 packages installed\n" \
	    "${pkg7}" -j "${JNAME}" -N
	atf_check -o inline:"1.2.3\n" "${pkg7}" -j ${JNAME} --version
}
activation_jail_cleanup()
{
	if [ -f jail.conf ]; then
		jail -f jail.conf -qr '*' || true
	fi
}

atf_test_case activation_root
activation_root_head()
{
	atf_set descr "Activation test with root"
	atf_set require.user "root"
	atf_set require.files "/rescue/sh /usr/bin/uname"
	atf_set require.progs "pkg ${pkg8}"
}
activation_root_body()
{
	pkg_prepare
	pkg_prepare_pkg
	pkg_prepare_root

	# An empty root is not bootstrapped
	atf_check -s exit:1 -e match:"package database non-existent" \
	    "${pkg7}" -r "${ROOT}" -N

	# Install fake pkg in our root
	atf_check "${pkg8}" -r "${ROOT}" install -qy pkg

	# Try again
	atf_check -e inline:"pkg: 1 packages installed\n" \
	    "${pkg7}" -r "${ROOT}" -N
}

atf_test_case add_jail cleanup
add_jail_head()
{
	atf_set descr "Install pkg in a jail"
	atf_set require.user "root"
	atf_set require.files "/rescue/sh /usr/bin/uname"
	atf_set require.progs "pkg ${pkg8}"
}
add_jail_body()
{
	pkg_prepare
	pkg_prepare_pkg
	pkg_prepare_root

	atf_check jail -f jail.conf -qc "${JNAME}"
	atf_check -s exit:1 -e match:"pkg is not installed" \
	    "${pkg7}" -j "${JNAME}" -N
	atf_check -e ignore -o match:"Installing pkg" \
	    "${pkg7}" -j "${JNAME}" add pkg-${PKGVER}.pkg
	# For this test we want a real pkg binary, not our fake one
	atf_check ln -f "${ROOT}${LOCALBASE}/sbin/pkg-static" \
	    "${ROOT}${LOCALBASE}/sbin/pkg"
	atf_check -e inline:"pkg: 1 packages installed\n" \
	    "${pkg7}" -j "${JNAME}" -N
	atf_check -o match:"pkg already bootstrapped" \
	    "${pkg7}" -j "${JNAME}" bootstrap -y
	atf_check \
	    "${pkg7}" -j "${JNAME}" bootstrap -qy
}
add_jail_cleanup()
{
	if [ -f jail.conf ]; then
		jail -f jail.conf -qr '*' || true
	fi
}

atf_test_case add_root
add_root_head()
{
	atf_set descr "Install pkg in a root"
	atf_set require.user "root"
	atf_set require.files "/rescue/sh /usr/bin/uname"
	atf_set require.progs "pkg ${pkg8}"
}
add_root_body()
{
	pkg_prepare
	pkg_prepare_pkg
	pkg_prepare_root

	atf_check -o match:"Creating package for pkg" "${pkg8}" create -l3 pkg
	atf_check -s exit:1 -e match:"package database non-existent" \
	    "${pkg7}" -r "${ROOT}" -N
	atf_check -e ignore -o match:"Installing pkg" \
	    "${pkg7}" -r "${ROOT}" add pkg-${PKGVER}.pkg
	atf_check -e inline:"pkg: 1 packages installed\n" \
	    "${pkg7}" -r "${ROOT}" -N
}

atf_test_case config
config_head()
{
	atf_set descr "Verify that pkg passes on configuration options"
	atf_set require.files "/rescue/sh /usr/bin/uname"
	atf_set require.progs "pkg ${pkg8}"
}
config_body()
{
	pkg_prepare

	atf_check -o inline:"FreeBSD:1:i386\n" \
	    -e match:"Major OS version upgrade detected" \
	    -e not-match:"Setting ABI requires setting OSVERSION" \
	    "${pkg7}" -oABI=FreeBSD:1:i386 -oOSVERSION=100000 config abi
	atf_check -o inline:"FreeBSD:1:i386\n" \
	    -e match:"Major OS version upgrade detected" \
	    -e not-match:"Setting ABI requires setting OSVERSION" \
	    "${pkg7}" -o ABI=FreeBSD:1:i386 -o OSVERSION=100000 config abi
	atf_check -o inline:"FreeBSD:1:i386\n" \
	    -e match:"Major OS version upgrade detected" \
	    -e not-match:"Setting ABI requires setting OSVERSION" \
	    "${pkg7}" --option=ABI=FreeBSD:1:i386 --option=OSVERSION=100000 config abi
	atf_check -o inline:"FreeBSD:1:i386\n" \
	    -e match:"Major OS version upgrade detected" \
	    -e not-match:"Setting ABI requires setting OSVERSION" \
	    "${pkg7}" --option ABI=FreeBSD:1:i386 --option OSVERSION=100000 config abi
}

mldsa_require()
{
	openssl list -signature-algorithms 2>/dev/null | grep -q ML-DSA-87 ||
	    atf_skip "openssl(1) does not support ML-DSA-87"
}

# Generate an ML-DSA key pair named after $1 using parameter set $2.
mldsa_genkey()
{
	atf_check openssl genpkey -algorithm "${2:-ML-DSA-87}" \
	    -out "$1.key" -outpubkey "$1.pub"
}

# Sign pkg.pkg with key $1, writing the raw signature to $2.
mldsa_sign()
{
	sha512 -q ${PKGFILE} | tr -d '\n' >digest
	atf_check openssl pkeyutl -sign -rawin -inkey "$1.key" \
	    -in digest -out "$2"
}

# Write pkg.pkg.pubkeysig from raw signature $1.
mldsa_pubkeysig()
{
	printf '$PKGSIGN:mldsa$' >${PKGFILE}.pubkeysig
	cat "$1" >>${PKGFILE}.pubkeysig
}

# Write pkg.pkg.sig in fingerprint format from key $1 and raw signature $2.
mldsa_certsig()
{
	{
		printf 'SIGNATURE\n'
		cat "$2"
		printf '\nTYPE\nmldsa\nCERT\n'
		cat "$1.pub"
		printf 'END\n'
	} >${PKGFILE}.sig
}

# Print a fingerprint file for $2 using hash function $1.
mldsa_fingerprint()
{
	printf 'function: "%s"\nfingerprint: "%s"\n' "$1" "$($1 -q "$2")"
}

atf_test_case mldsa_pubkey_good
mldsa_pubkey_good_head()
{
	atf_set descr "Bootstrap from a pkg.pkg with a valid mldsa pubkey signature"
	atf_set require.progs "pkg ${pkg8} openssl sha512 tar"
	atf_set require.user "root"
}
mldsa_pubkey_good_body()
{
	mldsa_require
	pkg_prepare
	pkg_prepare_pkg
	pkg_prepare_root
	mldsa_genkey k
	mldsa_sign k sig
	mldsa_pubkeysig sig
	find repo
	atf_check -o match:"Verifying signature with public key .*done" \
	    env SIGNATURE_TYPE=PUBKEY PUBKEY="${PWD}/k.pub" \
	    "${pkg7}" -r "${ROOT}" add "${PWD}/${PKGFILE}"
	atf_check -e inline:"pkg: 1 packages installed\n" \
	    "${pkg7}" -r "${ROOT}" -N
}

atf_test_case mldsa_pubkey_bad
mldsa_pubkey_bad_head()
{
	atf_set descr "Reject a pkg.pkg modified after mldsa signing"
	atf_set require.progs "pkg ${pkg8} openssl sha512 tar"
	atf_set require.user "root"
}
mldsa_pubkey_bad_body()
{
	mldsa_require
	pkg_prepare
	pkg_prepare_pkg
	pkg_prepare_root
	mldsa_genkey k
	mldsa_sign k sig
	mldsa_pubkeysig sig
	echo tampered >>${PKGFILE}
	atf_check -s exit:1 -o match:"failed" \
	    -e match:"Signature is not valid" \
	    env SIGNATURE_TYPE=PUBKEY PUBKEY="${PWD}/k.pub" \
	    "${pkg7}" -r "${ROOT}" add "${PWD}/${PKGFILE}"
	atf_check test ! -e root/usr/local/sbin/pkg-static
}

atf_test_case mldsa_pubkey_wrongkey
mldsa_pubkey_wrongkey_head()
{
	atf_set descr "Reject an mldsa signature checked against the wrong key"
	atf_set require.progs "pkg ${pkg8} openssl sha512 tar"
	atf_set require.user "root"
}
mldsa_pubkey_wrongkey_body()
{
	mldsa_require
	pkg_prepare
	pkg_prepare_pkg
	pkg_prepare_root
	mldsa_genkey k
	mldsa_genkey other
	mldsa_genkey k65 ML-DSA-65
	mldsa_sign k sig
	mldsa_pubkeysig sig
	# A different ML-DSA-87 key.
	atf_check -s exit:1 -o ignore -e match:"Signature is not valid" \
	    env SIGNATURE_TYPE=PUBKEY PUBKEY="${PWD}/other.pub" \
	    "${pkg7}" -r "${ROOT}" add "${PWD}/${PKGFILE}"
	# An ML-DSA-65 key with a matching ML-DSA-65 signature is refused.
	mldsa_sign k65 sig65
	mldsa_pubkeysig sig65
	atf_check -s exit:1 -o ignore -e match:"Signature is not valid" \
	    env SIGNATURE_TYPE=PUBKEY PUBKEY="${PWD}/k65.pub" \
	    "${pkg7}" -r "${ROOT}" add "${PWD}/${PKGFILE}"
	atf_check test ! -e root/usr/local/sbin/pkg-static
}

atf_test_case mldsa_fingerprint_good
mldsa_fingerprint_good_head()
{
	atf_set descr "Bootstrap from a pkg.pkg with a valid mldsa fingerprint signature"
	atf_set require.progs "pkg ${pkg8} openssl sha512 tar"
	atf_set require.user "root"
}
mldsa_fingerprint_good_body()
{
	mldsa_require
	pkg_prepare
	pkg_prepare_pkg
	pkg_prepare_root
	mldsa_genkey k
	mldsa_sign k sig
	mldsa_certsig k sig
	atf_check mkdir -p keys/trusted keys/revoked
	mldsa_fingerprint sha256 k.pub >keys/trusted/k
	atf_check -o match:"Verifying signature with trusted certificate k\.\.\. done" \
	    env SIGNATURE_TYPE=FINGERPRINTS FINGERPRINTS="${PWD}/keys" \
	    "${pkg7}" -r "${ROOT}" add "${PWD}/${PKGFILE}"
	# Reset the root to its initial non-bootstrapped state
	atf_check "${pkg7}" -r "${ROOT}" remove -fqy pkg
	# Revoking the key must cause the bootstrap to fail.
	atf_check mv keys/trusted/k keys/revoked/k
	atf_check cp keys/revoked/k keys/trusted/k
	atf_check -s exit:1 -o ignore -e match:"revoked certificate" \
	    env SIGNATURE_TYPE=FINGERPRINTS FINGERPRINTS="${PWD}/keys" \
	    "${pkg7}" -r "${ROOT}" add "${PWD}/${PKGFILE}"
}

atf_test_case mldsa_fingerprint_sha512
mldsa_fingerprint_sha512_head()
{
	atf_set descr "Trust and revoke mldsa certificates by SHA-512 fingerprint"
	atf_set require.progs "pkg ${pkg8} openssl sha512 tar"
	atf_set require.user "root"
}
mldsa_fingerprint_sha512_body()
{
	mldsa_require
	pkg_prepare
	pkg_prepare_pkg
	pkg_prepare_root
	mldsa_genkey k
	mldsa_sign k sig
	mldsa_certsig k sig
	atf_check mkdir -p keys/trusted keys/revoked
	mldsa_fingerprint sha512 k.pub >keys/trusted/k
	atf_check -o match:"Verifying signature with trusted certificate k\.\.\. done" \
	    env SIGNATURE_TYPE=FINGERPRINTS FINGERPRINTS="${PWD}/keys" \
	    "${pkg7}" -r "${ROOT}" add "${PWD}/${PKGFILE}"
	# Reset the root to its initial non-bootstrapped state
	atf_check "${pkg7}" -r "${ROOT}" remove -fqy pkg
	# A SHA-512 revocation applies even when trusted by SHA-256.
	mldsa_fingerprint sha256 k.pub >keys/trusted/k
	mldsa_fingerprint sha512 k.pub >keys/revoked/k
	atf_check -s exit:1 -o ignore -e match:"revoked certificate" \
	    env SIGNATURE_TYPE=FINGERPRINTS FINGERPRINTS="${PWD}/keys" \
	    "${pkg7}" -r "${ROOT}" add "${PWD}/${PKGFILE}"
}

atf_init_test_cases()
{
	atf_add_test_case activation
	atf_add_test_case activation_jail
	atf_add_test_case activation_root
	atf_add_test_case add_jail
	atf_add_test_case add_root
	atf_add_test_case config
	atf_add_test_case mldsa_fingerprint_good
	atf_add_test_case mldsa_fingerprint_sha512
	atf_add_test_case mldsa_pubkey_bad
	atf_add_test_case mldsa_pubkey_good
	atf_add_test_case mldsa_pubkey_wrongkey
}
