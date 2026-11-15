/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Ian Evans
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

/*
 * Software segmentation of TCP frames that carry CSUM_IP_TSO or
 * CSUM_IP6_TSO but cannot leave on a TSO-capable interface, for example
 * frames merged by host LRO and forwarded to a NIC without TSO.
 */

#include <sys/cdefs.h>
#include "opt_inet.h"
#include "opt_inet6.h"

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/mbuf.h>
#include <sys/counter.h>
#include <sys/socket.h>
#include <sys/sysctl.h>

#include <net/if.h>
#include <net/route.h>
#include <net/vnet.h>

#include <netinet/in.h>
#include <netinet/in_systm.h>
#include <netinet/in_pcb.h>
#include <netinet/ip.h>
#include <netinet/ip_var.h>
#include <netinet/ip6.h>
#include <netinet/tcp.h>
#include <netinet/tcp_var.h>

#include <machine/in_cksum.h>

/* Largest TCP/IPv4 header: 60 bytes of IP options, 60 of TCP options. */
#define	TCP_GSO_HDRMAX		120
#define	TCP_GSO_MINSEG		64	/* refuse absurdly small segments */
#define	TCP_GSO_MAXSEG		1024	/* bound the work per frame */

COUNTER_U64_DEFINE_EARLY(tcp_gso_fwd_whole);
COUNTER_U64_DEFINE_EARLY(tcp_gso_fwd_split);
COUNTER_U64_DEFINE_EARLY(tcp_gso_split_failed);

SYSCTL_NODE(_net_inet_tcp, OID_AUTO, gso,
    CTLFLAG_RW | CTLFLAG_MPSAFE, 0,
    "Host-merged TCP frames forwarded by this host");
SYSCTL_COUNTER_U64(_net_inet_tcp_gso, OID_AUTO, forwarded_whole,
    CTLFLAG_RD, &tcp_gso_fwd_whole,
    "Merged frames sent whole to a TSO-capable egress");
SYSCTL_COUNTER_U64(_net_inet_tcp_gso, OID_AUTO, forwarded_split,
    CTLFLAG_RD, &tcp_gso_fwd_split,
    "Merged frames split into segments in software");
SYSCTL_COUNTER_U64(_net_inet_tcp_gso, OID_AUTO, split_failed,
    CTLFLAG_RD, &tcp_gso_split_failed,
    "Merged frames dropped because splitting failed");

void
tcp_gso_count(int which)
{

	switch (which) {
	case TCP_GSO_FWD_WHOLE:
		counter_u64_add(tcp_gso_fwd_whole, 1);
		break;
	case TCP_GSO_FWD_SPLIT:
		counter_u64_add(tcp_gso_fwd_split, 1);
		break;
	case TCP_GSO_SPLIT_FAILED:
		counter_u64_add(tcp_gso_split_failed, 1);
		break;
	}
}

/* IP and TCP header lengths of a frame that starts at its IP header. */
static int
tcp_gso_hdrlens(struct mbuf *m, int v6, u_int *iphlen, u_int *hlen)
{
	u_char b;

	if (v6) {
		*iphlen = sizeof(struct ip6_hdr);
	} else {
		m_copydata(m, 0, 1, (caddr_t)&b);
		*iphlen = (b & 0x0f) << 2;
	}
	if (*iphlen < sizeof(struct ip) ||
	    m->m_pkthdr.len < *iphlen + sizeof(struct tcphdr))
		return (EINVAL);
	/* th_off is the high nibble of byte 12 of the TCP header. */
	m_copydata(m, *iphlen + 12, 1, (caddr_t)&b);
	*hlen = *iphlen + (b >> 4) * 4;
	if (*hlen < *iphlen + sizeof(struct tcphdr) || *hlen > TCP_GSO_HDRMAX ||
	    *hlen > m->m_pkthdr.len)
		return (EINVAL);
	return (0);
}

/*
 * True if one segment (tso_segsz payload plus headers) fits the MTU of
 * the next hop, so the frame can go out without breaking PMTU rules.
 */
int
tcp_gso_fits(struct mbuf *m, int v6, u_long mtu)
{
	u_int iphlen, hlen;

	if (tcp_gso_hdrlens(m, v6, &iphlen, &hlen) != 0)
		return (0);
	return (m->m_pkthdr.tso_segsz != 0 &&
	    (u_long)m->m_pkthdr.tso_segsz + hlen <= mtu);
}

/*
 * Give a merged frame the checksum state tcp_output() gives its TSO
 * frames: the pseudo-header sum covers the whole TCP length, and the TCP
 * checksum is requested from the delayed-checksum code or the NIC. The
 * sender's seed is not trusted. *mp is updated; it is NULL if the header
 * pullup failed (the pullup freed the chain).
 */
int
tcp_gso_prepare(struct mbuf **mp, int v6)
{
	struct mbuf *m = *mp;
#ifdef INET
	struct ip *ip;
#endif
#ifdef INET6
	struct ip6_hdr *ip6;
#endif
	struct tcphdr *th;
	u_int iphlen, hlen, tcplen;
	int error;

	if (m->m_pkthdr.len > TCP_GSO_HDRMAX)
		m = m_pullup(m, TCP_GSO_HDRMAX);
	else
		m = m_pullup(m, m->m_pkthdr.len);
	*mp = m;
	if (m == NULL)
		return (ENOBUFS);
	error = tcp_gso_hdrlens(m, v6, &iphlen, &hlen);
	if (error != 0)
		return (error);
	tcplen = m->m_pkthdr.len - iphlen;
	if (v6) {
#ifdef INET6
		ip6 = mtod(m, struct ip6_hdr *);
		if (ip6->ip6_nxt != IPPROTO_TCP || tcplen > IPV6_MAXPACKET)
			return (EINVAL);
		ip6->ip6_plen = htons(tcplen);
		th = (struct tcphdr *)((char *)ip6 + iphlen);
		th->th_sum = in6_cksum_pseudo(ip6, tcplen, IPPROTO_TCP, 0);
#else
		return (EAFNOSUPPORT);
#endif
	} else {
#ifdef INET
		ip = mtod(m, struct ip *);
		if (m->m_pkthdr.len > IP_MAXPACKET || ip->ip_p != IPPROTO_TCP)
			return (EINVAL);
		ip->ip_len = htons(m->m_pkthdr.len);
		ip->ip_sum = 0;
		th = (struct tcphdr *)((char *)ip + iphlen);
		th->th_sum = in_pseudo(ip->ip_src.s_addr, ip->ip_dst.s_addr,
		    htons(tcplen + IPPROTO_TCP));
#else
		return (EAFNOSUPPORT);
#endif
	}
	m->m_pkthdr.csum_flags &= ~(CSUM_L4_CALC | CSUM_L4_VALID);
	m->m_pkthdr.csum_flags |= v6 ? CSUM_IP6_TCP : CSUM_IP_TCP;
	m->m_pkthdr.csum_data = offsetof(struct tcphdr, th_sum);
	return (0);
}

/*
 * Split a merged frame into segments of tso_segsz payload bytes. Each
 * segment gets its own copy of the headers and a reference to its slice
 * of the original clusters, and is linked to the next with m_nextpkt.
 * The original is always consumed. NULL means the split failed.
 */
struct mbuf *
tcp_gso_split(struct mbuf *m, int v6)
{
	struct mbuf *head, *seg, *pay, **tailp, *next;
#ifdef INET
	struct ip *ip;
#endif
#ifdef INET6
	struct ip6_hdr *ip6;
#endif
	struct tcphdr *th;
	uint8_t hdr[TCP_GSO_HDRMAX];
	u_int iphlen, hlen, segsz, plen, nseg, off, len, i, tcplen;
	uint32_t seq;
	int flags, sflags;

	head = NULL;
	tailp = &head;
	if (m == NULL)
		return (NULL);
	if (m->m_pkthdr.len > TCP_GSO_HDRMAX)
		m = m_pullup(m, TCP_GSO_HDRMAX);
	else
		m = m_pullup(m, m->m_pkthdr.len);
	if (m == NULL)
		return (NULL);
#ifndef INET6
	if (v6)
		goto fail;
#endif
#ifndef INET
	if (!v6)
		goto fail;
#endif
	if (tcp_gso_hdrlens(m, v6, &iphlen, &hlen) != 0)
		goto fail;
	segsz = m->m_pkthdr.tso_segsz;
	if (segsz < TCP_GSO_MINSEG || m->m_pkthdr.len <= hlen)
		goto fail;
	plen = m->m_pkthdr.len - hlen;
	nseg = howmany(plen, segsz);
	if (nseg > TCP_GSO_MAXSEG)
		goto fail;
	m_copydata(m, 0, hlen, (caddr_t)hdr);
	th = (struct tcphdr *)(hdr + iphlen);
	seq = ntohl(th->th_seq);
	flags = tcp_get_flags(th);

	for (i = 0, off = 0; i < nseg; i++, off += len) {
		len = MIN(segsz, plen - off);
		pay = m_copym(m, hlen + off, len, M_NOWAIT);
		if (pay == NULL)
			goto fail;
		seg = m_gethdr(M_NOWAIT, MT_DATA);
		if (seg == NULL) {
			m_freem(pay);
			goto fail;
		}
		if (!m_dup_pkthdr(seg, m, M_NOWAIT)) {
			m_free(seg);
			m_freem(pay);
			goto fail;
		}
		/* Room for the link header, in the mbuf with IP and TCP. */
		if (hlen + max_linkhdr <= MHLEN)
			seg->m_data += max_linkhdr;
		bcopy(hdr, mtod(seg, void *), hlen);
		seg->m_len = hlen;
		seg->m_next = pay;
		seg->m_pkthdr.len = hlen + len;
		seg->m_pkthdr.csum_flags &= ~(CSUM_TSO | CSUM_L4_CALC |
		    CSUM_L4_VALID);
		/* lro_nsegs shares the field: a segment is one segment. */
		seg->m_pkthdr.tso_segsz = 0;
		seg->m_pkthdr.csum_flags |= v6 ? CSUM_IP6_TCP : CSUM_IP_TCP;
		seg->m_pkthdr.csum_data = offsetof(struct tcphdr, th_sum);

		tcplen = hlen - iphlen + len;
		if (v6) {
#ifdef INET6
			ip6 = mtod(seg, struct ip6_hdr *);
			ip6->ip6_plen = htons(tcplen);
			th = (struct tcphdr *)((char *)ip6 + iphlen);
#endif
		} else {
#ifdef INET
			ip = mtod(seg, struct ip *);
			ip->ip_len = htons(hlen + len);
			ip->ip_id = htons(ntohs(ip->ip_id) + i);
			ip->ip_sum = 0;
			th = (struct tcphdr *)((char *)ip + iphlen);
#endif
		}
		th->th_seq = htonl(seq + off);
		sflags = flags;
		if (i != nseg - 1)
			sflags &= ~(TH_FIN | TH_PUSH);
		if (i != 0)
			sflags &= ~TH_CWR;
		tcp_set_flags(th, sflags);
		if (v6) {
#ifdef INET6
			th->th_sum = in6_cksum_pseudo(ip6, tcplen, IPPROTO_TCP,
			    0);
#endif
		} else {
#ifdef INET
			th->th_sum = in_pseudo(ip->ip_src.s_addr,
			    ip->ip_dst.s_addr, htons(tcplen + IPPROTO_TCP));
#endif
		}

		*tailp = seg;
		tailp = &seg->m_nextpkt;
	}
	m_freem(m);
	return (head);

fail:
	for (seg = head; seg != NULL; seg = next) {
		next = seg->m_nextpkt;
		m_freem(seg);
	}
	m_freem(m);
	return (NULL);
}
