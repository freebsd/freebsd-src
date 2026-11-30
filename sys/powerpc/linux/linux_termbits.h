/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2025 Justin Hibbits
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#ifndef	_LINUX_TERMBITS_H_
#define	_LINUX_TERMBITS_H_


/* Linux termio c_cc values */
/* c_cc characters */
#define LINUX_VINTR		 0
#define LINUX_VQUIT		 1
#define LINUX_VERASE		 2
#define LINUX_VKILL		 3
#define LINUX_VEOF		 4
#define LINUX_VMIN		 5
#define LINUX_VEOL		 6
#define LINUX_VTIME		 7
#define LINUX_VEOL2		 8
#define LINUX_VSWTC	         9
#define LINUX_VWERASE 		10
#define LINUX_VREPRINT		11
#define LINUX_VSUSP 		12
#define LINUX_VSTART		13
#define LINUX_VSTOP		14
#define LINUX_VLNEXT		15
#define LINUX_VDISCARD		16

#define	LINUX_NCC		10

/* c_iflag bits */
#define LINUX_IXON	0x0200
#define LINUX_IXOFF	0x0400
#define	LINUX_IXANY	0x0800
#define LINUX_IUCLC	0x1000

/* c_oflag bits */
#define LINUX_ONLCR	0x00002
#define LINUX_OLCUC	0x00004
#define LINUX_NLDLY	0x00300
#define   LINUX_NL0	0x00000
#define   LINUX_NL1	0x00100
#define LINUX_TABDLY	0x00c00
#define   LINUX_TAB0	0x00000
#define   LINUX_TAB1	0x00400
#define   LINUX_TAB2	0x00800
#define   LINUX_TAB3	0x00c00
#define   LINUX_XTABS	0x00c00		/* required by POSIX to == TAB3 */
#define LINUX_CRDLY	0x03000
#define   LINUX_CR0	0x00000
#define   LINUX_CR1	0x01000
#define   LINUX_CR2	0x02000
#define   LINUX_CR3	0x03000
#define LINUX_FFDLY	0x04000
#define   LINUX_FF0	0x00000
#define   LINUX_FF1	0x04000
#define LINUX_BSDLY	0x08000
#define   LINUX_BS0	0x00000
#define   LINUX_BS1	0x08000
#define LINUX_VTDLY	0x10000
#define   LINUX_VT0	0x00000
#define   LINUX_VT1	0x10000
/* Linux c_oflag masks */
#define	LINUX_OPOST		0x0000001

/* c_cflag bit meaning */
#define LINUX_CBAUD	0x000000ff
#define LINUX_CBAUDEX	0x00000000
#define LINUX_BOTHER	0x0000001f
#define LINUX_IBSHIFT	16
#define LINUX_CIBAUD	(LINUX_CBAUD << LINUX_IBSHIFT)
#define LINUX_CSIZE	0x00000300
#define LINUX_CS5	0x00000000
#define LINUX_CS6	0x00000100
#define LINUX_CS7	0x00000200
#define LINUX_CS8	0x00000300
#define LINUX_CSTOPB	0x00000400
#define LINUX_CREAD	0x00000800
#define LINUX_PARENB	0x00001000
#define LINUX_PARODD	0x00002000
#define LINUX_HUPCL	0x00004000
#define LINUX_CLOCAL	0x00008000

/* c_lflag bits */
#define LINUX_ISIG	0x00000080
#define LINUX_ICANON	0x00000100
#define LINUX_XCASE	0x00004000
#define LINUX_ECHO	0x00000008
#define LINUX_ECHOE	0x00000002
#define LINUX_ECHOK	0x00000004
#define LINUX_ECHONL	0x00000010
#define LINUX_NOFLSH	0x80000000
#define LINUX_TOSTOP	0x00400000
#define LINUX_ECHOCTL	0x00000040
#define LINUX_ECHOPRT	0x00000020
#define LINUX_ECHOKE	0x00000001
#define LINUX_FLUSHO	0x00800000
#define LINUX_PENDIN	0x20000000
#define LINUX_IEXTEN	0x00000400

/* Linux termios c_cc values */
/* In addition to the termio values */
#define	LINUX_VSTATUS		18
#define	LINUX_NCCS		19

#define	LINUX_POSIX_VDISABLE	'\0'

/* Linux c_iflag masks */
#define	LINUX_IGNBRK		0x0000001
#define	LINUX_BRKINT		0x0000002
#define	LINUX_IGNPAR		0x0000004
#define	LINUX_PARMRK		0x0000008
#define	LINUX_INPCK		0x0000010
#define	LINUX_ISTRIP		0x0000020
#define	LINUX_INLCR		0x0000040
#define	LINUX_IGNCR		0x0000080
#define	LINUX_ICRNL		0x0000100

#define	LINUX_IMAXBEL		0x0002000
#define	LINUX_IUTF8		0x0004000


#define	LINUX_B0		0x00000000
#define	LINUX_B50		0x00000001
#define	LINUX_B75		0x00000002
#define	LINUX_B110		0x00000003
#define	LINUX_B134		0x00000004
#define	LINUX_B150		0x00000005
#define	LINUX_B200		0x00000006
#define	LINUX_B300		0x00000007
#define	LINUX_B600		0x00000008
#define	LINUX_B1200		0x00000009
#define	LINUX_B1800		0x0000000a
#define	LINUX_B2400		0x0000000b
#define	LINUX_B4800		0x0000000c
#define	LINUX_B9600		0x0000000d
#define	LINUX_B19200		0x0000000e
#define	LINUX_B38400		0x0000000f
#define	LINUX_EXTA		LINUX_B19200
#define	LINUX_EXTB		LINUX_B38400

#define	LINUX_B57600		0x00000010
#define	LINUX_B115200		0x00000011

#define	LINUX_CRTSCTS		0x80000000

#endif	/* _LINUX_TERMBITS_H_ */

