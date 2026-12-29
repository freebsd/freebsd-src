/*-
 * Copyright (c) 2014-2016 Andrey V. Elsukov <ae@FreeBSD.org>
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "opt_inet6.h"
#include "opt_ipstealth.h"
#include "opt_sctp.h"

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/mbuf.h>
#include <sys/socket.h>
#include <sys/kernel.h>
#include <sys/sysctl.h>

#include <net/if.h>
#include <net/if_var.h>
#include <net/if_private.h>
#include <net/route.h>
#include <net/route/nhop.h>
#include <net/pfil.h>
#include <net/vnet.h>

#include <netinet/in.h>
#include <netinet/in_kdtrace.h>
#include <netinet/in_var.h>
#include <netinet/ip_var.h>
#include <netinet/ip6.h>
#include <netinet/icmp6.h>
#include <netinet6/in6_var.h>
#include <netinet6/in6_fib.h>
#include <netinet6/ip6_var.h>
#include <netinet6/nd6.h>
#include <netinet6/scope6_var.h>

#include <security/mac/mac_framework.h>

#if defined(SCTP) || defined(SCTP_SUPPORT)
#include <netinet/sctp_crc32.h>
#endif

static int
ip6_findroute(struct nhop_object **pnh, const struct sockaddr_in6 *dst,
    struct mbuf *m)
{
	struct nhop_object *nh;

	/*
	 * A link-local next hop that a pfil hook chose (ipfw fwd) has its
	 * zone embedded in the address, not in sin6_scope_id.
	 */
	nh = fib6_lookup(M_GETFIB(m), &dst->sin6_addr,
	    ntohs(in6_getscope(&dst->sin6_addr)), NHR_NONE, m->m_pkthdr.flowid);
       if (nh == NULL) {
		IP6STAT_INC(ip6s_noroute);
		IP6STAT_INC(ip6s_cantforward);
		icmp6_error(m, ICMP6_DST_UNREACH,
		    ICMP6_DST_UNREACH_NOROUTE, 0);
		return (EHOSTUNREACH);
	}
	if (nh->nh_flags & NHF_BLACKHOLE) {
		IP6STAT_INC(ip6s_cantforward);
		m_freem(m);
		return (EHOSTUNREACH);
	}

	if (nh->nh_flags & NHF_REJECT) {
		IP6STAT_INC(ip6s_cantforward);
		icmp6_error(m, ICMP6_DST_UNREACH,
		    ICMP6_DST_UNREACH_REJECT, 0);
		return (EHOSTUNREACH);
	}

	*pnh = nh;

	return (0);
}

struct mbuf*
ip6_tryforward(struct mbuf *m)
{
	struct sockaddr_in6 dst;
	struct in6_addr in_src, in_dst;	/* before the inbound hooks */
	struct in6_addr odst;		/* before the outbound hooks */
	struct nhop_object *nh;
	struct m_tag *fwd_tag;
	struct ip6_hdr *ip6;
	struct ifnet *rcvif;
	struct mbuf *mcopy = NULL;
	uint32_t plen;
	int error;

	/* Frames merged by host LRO are sent or split by ip6_forward(). */
	if ((m->m_pkthdr.csum_flags & CSUM_IP6_TSO) != 0)
		return (m);

	/*
	 * Fallback conditions to ip6_input for slow path processing.
	 * As in ip_tryforward(), this includes packets received on a
	 * loopback interface: this host routed them there, and their
	 * destination may be an address in another FIB.
	 */
	ip6 = mtod(m, struct ip6_hdr *);
	if ((m->m_flags & (M_BCAST | M_MCAST)) != 0 ||
	    (m->m_pkthdr.rcvif->if_flags & IFF_LOOPBACK) != 0 ||
	    ip6->ip6_nxt == IPPROTO_HOPOPTS ||
	    IN6_IS_ADDR_MULTICAST(&ip6->ip6_dst) ||
	    IN6_IS_ADDR_LINKLOCAL(&ip6->ip6_dst) ||
	    IN6_IS_ADDR_LINKLOCAL(&ip6->ip6_src) ||
	    IN6_IS_ADDR_UNSPECIFIED(&ip6->ip6_dst) ||
	    IN6_IS_ADDR_UNSPECIFIED(&ip6->ip6_src) ||
	    IN6_IS_ADDR_LOOPBACK(&ip6->ip6_dst) ||
	    IN6_IS_ADDR_LOOPBACK(&ip6->ip6_src) ||
	    in6_fibhasaddr(M_GETFIB(m), &ip6->ip6_dst))
		return (m);
	/*
	 * Check that the amount of data in the buffers
	 * is as at least much as the IPv6 header would have us expect.
	 * Trim mbufs if longer than we expect.
	 * Drop packet if shorter than we expect.
	 */
	rcvif = m->m_pkthdr.rcvif;
	plen = ntohs(ip6->ip6_plen);
	if (plen == 0) {
		/*
		 * Jumbograms must have hop-by-hop header and go via
		 * slow path.
		 */
		IP6STAT_INC(ip6s_badoptions);
		goto dropin;
	}
	if (m->m_pkthdr.len - sizeof(struct ip6_hdr) < plen) {
		IP6STAT_INC(ip6s_tooshort);
		in6_ifstat_inc(rcvif, ifs6_in_truncated);
		goto dropin;
	}
	if (m->m_pkthdr.len > sizeof(struct ip6_hdr) + plen) {
		if (m->m_len == m->m_pkthdr.len) {
			m->m_len = sizeof(struct ip6_hdr) + plen;
			m->m_pkthdr.len = sizeof(struct ip6_hdr) + plen;
		} else
			m_adj(m, sizeof(struct ip6_hdr) + plen -
			    m->m_pkthdr.len);
	}

	bzero(&dst, sizeof(dst));
	dst.sin6_family = AF_INET6;
	dst.sin6_len = sizeof(dst);
	dst.sin6_addr = ip6->ip6_dst;
	in_src = ip6->ip6_src;
	in_dst = ip6->ip6_dst;

	/*
	 * Incoming packet firewall processing.
	 */
	if (!PFIL_HOOKED_IN(V_inet6_pfil_head))
		goto passin;
	switch (pfil_mbuf_in(V_inet6_pfil_head, &m, rcvif, NULL)) {
	case PFIL_PASS:
		break;
	case PFIL_CONSUMED:
		/* A hook sent the packet on itself (pf route-to). */
		return (NULL);
	default:
		goto dropin;
	}
	/*
	 * If packet filter sets the M_FASTFWD_OURS flag, this means
	 * that new destination or next hop is our local address.
	 * So, we can just go back to ip6_input.
	 * XXX: should we decrement ip6_hlim in such case?
	 *
	 * Also it can forward packet to another destination, e.g.
	 * M_IP6_NEXTHOP flag is set and fwd_tag is attached to mbuf.
	 */
	if (m->m_flags & M_FASTFWD_OURS)
		return (m);

	ip6 = mtod(m, struct ip6_hdr *);
	if ((m->m_flags & M_IP6_NEXTHOP) &&
	    (fwd_tag = m_tag_find(m, PACKET_TAG_IPFORWARD, NULL)) != NULL) {
		/*
		 * Now we will find route to forwarded by pfil destination.
		 */
		bcopy((fwd_tag + 1), &dst, sizeof(dst));
		m->m_flags &= ~M_IP6_NEXTHOP;
		m_tag_delete(m, fwd_tag);
	} else if (!IN6_ARE_ADDR_EQUAL(&dst.sin6_addr, &ip6->ip6_dst)) {
		/*
		 * A hook rewrote the destination (pf rdr).  If it is now one
		 * of our addresses, ip6_input() delivers the packet; the
		 * route to a local address would send it out the loopback
		 * interface instead.
		 */
		if (in6_fibhasaddr(M_GETFIB(m), &ip6->ip6_dst)) {
			m->m_flags |= M_FASTFWD_OURS;
			return (m);
		}
		dst.sin6_addr = ip6->ip6_dst;
	}
passin:
	/*
	 * Hop limit, checked after the inbound hooks as on the other
	 * forwarding paths: a packet they drop gets no time exceeded error.
	 */
#ifdef IPSTEALTH
	if (!V_ip6stealth)
#endif
	if (ip6->ip6_hlim <= IPV6_HLIMDEC) {
		icmp6_error(m, ICMP6_TIME_EXCEEDED,
		    ICMP6_TIME_EXCEED_TRANSIT, 0);
		m = NULL;
		goto dropin;
	}
	/*
	 * Decrement it here, before the route lookup and the outbound hooks,
	 * as ip_tryforward() and ip6_forward() do: the hooks then see the
	 * hop limit the packet leaves with, and a hook that transmits the
	 * packet itself (pf route-to) does not skip the decrement.
	 */
#ifdef IPSTEALTH
	if (!V_ip6stealth)
#endif
		ip6->ip6_hlim -= IPV6_HLIMDEC;
	/*
	 * Find route to destination.
	 */
	if (ip6_findroute(&nh, &dst, m) != 0) {
		m = NULL;
		in6_ifstat_inc(rcvif, ifs6_in_noroute);
		goto dropin;
	}
	if (!PFIL_HOOKED_OUT(V_inet6_pfil_head))
		goto passout;

	/*
	 * Outgoing packet firewall processing.
	 */
	odst = ip6->ip6_dst;
	switch (pfil_mbuf_fwd(V_inet6_pfil_head, &m, nh->nh_ifp, NULL)) {
	case PFIL_PASS:
		break;
	case PFIL_CONSUMED:
		/*
		 * A hook sent the packet on itself (pf route-to) or in
		 * fragments (pf refragmentation).
		 */
		return (NULL);
	default:
		goto dropout;
	}

	/*
	 * If packet filter sets the M_FASTFWD_OURS flag, this means
	 * that new destination or next hop is our local address.
	 * So, we can just go back to ip6_input.
	 *
	 * Also it can forward packet to another destination, e.g.
	 * M_IP6_NEXTHOP flag is set and fwd_tag is attached to mbuf.
	 */
	if (m->m_flags & M_FASTFWD_OURS) {
		/*
		 * The hop limit is already decremented, but now we are
		 * the destination and ip6_input() does not look at it.
		 */
		return (m);
	}
	/*
	 * Again. A packet filter could change the destination address.
	 */
	ip6 = mtod(m, struct ip6_hdr *);
	if (m->m_flags & M_IP6_NEXTHOP)
		fwd_tag = m_tag_find(m, PACKET_TAG_IPFORWARD, NULL);
	else
		fwd_tag = NULL;

	if (fwd_tag != NULL ||
	    !IN6_ARE_ADDR_EQUAL(&odst, &ip6->ip6_dst)) {
		if (fwd_tag != NULL) {
			bcopy((fwd_tag + 1), &dst, sizeof(dst));
			m->m_flags &= ~M_IP6_NEXTHOP;
			m_tag_delete(m, fwd_tag);
		} else {
			/* As after the inbound hooks. */
			if (in6_fibhasaddr(M_GETFIB(m), &ip6->ip6_dst)) {
				m->m_flags |= M_FASTFWD_OURS;
				return (m);
			}
			dst.sin6_addr = ip6->ip6_dst;
		}
		/*
		 * Redo route lookup with new destination address
		 */
		if (ip6_findroute(&nh, &dst, m) != 0) {
			m = NULL;
			goto dropout;
		}
	}
passout:
	/* The route the packet leaves by: an outbound hook may have changed it. */
	if (m->m_pkthdr.len > nh->nh_mtu) {
		in6_ifstat_inc(nh->nh_ifp, ifs6_in_toobig);
		icmp6_error(m, ICMP6_PACKET_TOO_BIG, 0, nh->nh_mtu);
		m = NULL;
		goto dropout;
	}

	/*
	 * A packet leaving through the interface it arrived on could have
	 * gone to the next hop directly, so keep a copy to send its source a
	 * redirect.  Not when the route came from a redirect, nor when a
	 * packet filter rewrote the addresses or chose the next hop: the
	 * packets must then keep coming through us.
	 */
	if (nh->nh_ifp == rcvif && V_ip6_sendredirects &&
	    (nh->nh_flags & NHF_REDIRECT) == 0 &&
	    IN6_ARE_ADDR_EQUAL(&dst.sin6_addr, &in_dst) &&
	    IN6_ARE_ADDR_EQUAL(&ip6->ip6_src, &in_src))
		mcopy = m_copym(m, 0, imin(m->m_pkthdr.len, ICMPV6_PLD_MAXLEN),
		    M_NOWAIT);

	/*
	 * If TCP/UDP header still needs a valid checksum and interface will not
	 * calculate it for us, do it here.
	 */
	if (__predict_false(m->m_pkthdr.csum_flags & CSUM_DELAY_DATA_IPV6 &
	    ~nh->nh_ifp->if_hwassist)) {
		int offset = ip6_lasthdr(m, 0, IPPROTO_IPV6, NULL);

		if (offset < sizeof(struct ip6_hdr) || offset > m->m_pkthdr.len)
			goto drop;
		in6_delayed_cksum(m, m->m_pkthdr.len - offset, offset);
		m->m_pkthdr.csum_flags &= ~CSUM_DELAY_DATA_IPV6;
	}
#if defined(SCTP) || defined(SCTP_SUPPORT)
	if (__predict_false(m->m_pkthdr.csum_flags & CSUM_IP6_SCTP &
	    ~nh->nh_ifp->if_hwassist)) {
		int offset = ip6_lasthdr(m, 0, IPPROTO_IPV6, NULL);

		sctp_delayed_cksum(m, offset);
		m->m_pkthdr.csum_flags &= ~CSUM_IP6_SCTP;
	}
#endif

#ifdef MAC
	/*
	 * With redirects enabled, ip6_forward() used to send these packets
	 * through nd6_output_ifp().  Preserve its transmit labeling.
	 */
	if (V_ip6_sendredirects)
		mac_netinet6_nd6_send(nh->nh_ifp, m);
#endif
	m_clrprotoflags(m);	/* Avoid confusing lower layers. */
	IP_PROBE(send, NULL, NULL, ip6, nh->nh_ifp, NULL, ip6);

	if (nh->nh_flags & NHF_GATEWAY)
		dst.sin6_addr = nh->gw6_sa.sin6_addr;
	error = (*nh->nh_ifp->if_output)(nh->nh_ifp, m,
	    (struct sockaddr *)&dst, NULL);
	if (error != 0) {
		in6_ifstat_inc(nh->nh_ifp, ifs6_out_discard);
		IP6STAT_INC(ip6s_cantforward);
		m_freem(mcopy);
	} else {
		in6_ifstat_inc(nh->nh_ifp, ifs6_out_forward);
		IP6STAT_INC(ip6s_forward);
		if (mcopy != NULL) {
			IP6STAT_INC(ip6s_redirectsent);
			icmp6_redirect_output(mcopy, nh);
		}
	}
	return (NULL);
dropin:
	in6_ifstat_inc(rcvif, ifs6_in_discard);
	goto drop;
dropout:
	in6_ifstat_inc(nh->nh_ifp, ifs6_out_discard);
drop:
	if (m != NULL)
		m_freem(m);
	m_freem(mcopy);
	return (NULL);
}
