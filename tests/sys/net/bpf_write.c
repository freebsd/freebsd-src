/*
 * SPDX-License-Identifier: ISC
 *
 * Copyright (c) 2026 Lexi Winter <ivy@FreeBSD.org>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

#include <net/bpf.h>
#include <net/if.h>

#include <ctype.h>
#include <err.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void	usage(void) __dead2;

/*
 * Write a packet, given in hexadecimal, to a DLT_NULL interface using bpf(4).
 * The address family is used for the DLT_NULL header, and doesn't have to match
 * the packet.  With -f, enable feedback mode.
 *
 * The packet can be generated using scapy, for example:
 *
 *	from scapy.all import *
 *	print(raw(IP(src="169.254.0.1", dst="169.254.0.2", id=0)/ICMP()).hex())
 */
int
main(int argc, char *argv[])
{
	u_char buf[2048];
	struct ifreq ifr = {};
	size_t len;
	ssize_t n;
	const char *p;
	uint32_t af;
	int ch, fd;
	u_int dlt, feedback = 0;

	while ((ch = getopt(argc, argv, "f")) != -1) {
		switch (ch) {
		case 'f':
			feedback = 1;
			break;
		default:
			usage();
		}
	}
	argc -= optind;
	argv += optind;
	if (argc != 3)
		usage();

	if (strcmp(argv[1], "inet") == 0)
		af = AF_INET;
	else if (strcmp(argv[1], "inet6") == 0)
		af = AF_INET6;
	else
		usage();

	memcpy(buf, &af, sizeof(af));
	len = sizeof(af);
	for (p = argv[2]; *p != '\0'; p += 2) {
		if (len == sizeof(buf))
			errx(1, "packet too long");
		if (isxdigit((u_char)p[0]) == 0 ||
		    isxdigit((u_char)p[1]) == 0)
			errx(1, "invalid packet");
		(void)sscanf(p, "%2hhx", &buf[len++]);
	}

	if ((fd = open("/dev/bpf", O_RDWR)) == -1)
		err(1, "/dev/bpf");
	if (strlcpy(ifr.ifr_name, argv[0], sizeof(ifr.ifr_name)) >=
	    sizeof(ifr.ifr_name))
		errx(1, "%s: interface name too long", argv[0]);
	if (ioctl(fd, BIOCSETIF, &ifr) == -1)
		err(1, "BIOCSETIF: %s", argv[0]);
	if (ioctl(fd, BIOCGDLT, &dlt) == -1)
		err(1, "BIOCGDLT");
	if (dlt != DLT_NULL)
		errx(1, "%s: not a DLT_NULL interface", argv[0]);
	if (ioctl(fd, BIOCFEEDBACK, &feedback) == -1)
		err(1, "BIOCFEEDBACK");

	if ((n = write(fd, buf, len)) == -1)
		err(1, "write");
	if ((size_t)n != len)
		errx(1, "short write");

	return (0);
}

static void
usage(void)
{
	(void)fprintf(stderr,
	    "usage: bpf_write [-f] interface inet|inet6 packet\n");
	exit(1);
}
