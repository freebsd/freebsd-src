/*
 * Copyright (c) 2026 Timo Voelker
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "opt_inet6.h"
#include "opt_inet.h"

#include <sys/mbuf.h>
#include <sys/systm.h>
#include <sys/socket.h>
#include <sys/sbuf.h>
#include <sys/sysctl.h>

#include <net/if.h>
#include <net/if_var.h>
#include <net/if_tx_offload.h>
#include <net/if_private.h>
#include <net/ethernet.h>

#if defined(INET) || defined(INET6)
#include <machine/in_cksum.h>
#include <netinet/in.h>
#include <netinet/in_var.h>
#include <netinet/ip.h>
#include <netinet/ip_carp.h>
#include <netinet/sctp_crc32.h>
#include <netinet/tcp.h>
#include <netinet/udp.h>
#endif /* defined(INET) || defined(INET6) */

#ifdef INET
#include <net/debugnet.h>
#include <netinet/if_ether.h>
#include <netinet/ip_var.h>
#endif /* INET */

#ifdef INET6
#include <netinet6/in6_var.h>
#include <netinet6/ip6_var.h>
#include <netinet/ip6.h>
#endif /* INET6 */

#define IF_TX_OFFLOAD_DEBUG 0

#if IF_TX_OFFLOAD_DEBUG
#define IF_TX_OFFLOAD_LOG(a, ...) printf("%s:%d: " a "\n", __func__, __LINE__, \
    ##__VA_ARGS__)
#else
#define IF_TX_OFFLOAD_LOG(a, ...)
#endif /* IF_TX_OFFLOAD_DEBUG */

SYSCTL_NODE(_net, OID_AUTO, offload, CTLFLAG_RD | CTLFLAG_MPSAFE, 0,
    "Network interface offload capabilities");

#ifdef INET
/*
 * Computes and inserts the IPv4 header checksum in the mbuf m.
 * offset is the mbuf offset to the IPv4 header.
 */
static struct mbuf *
if_tx_offload_csum_ipv4(struct mbuf *m, uint16_t offset)
{
	struct ip *ip;
	uint16_t ip_hdr_length;

	/* pullup the IP header. */
	m = m_pullup(m, offset + m->m_pkthdr.offload_l4_hdr_offset);
	if (m == NULL)
		return (NULL);

	ip = (struct ip *)mtodo(m, m->m_pkthdr.offload_l3_hdr_offset);
	ip_hdr_length = (ip->ip_hl << 2);
	IF_TX_OFFLOAD_LOG(
	    "Compute IPv4 header checksum with offset=%d, ip_hdr_length=%d",
	    offset, ip_hdr_length);
	ip->ip_sum = 0;
	ip->ip_sum = in_cksum_skip(m, offset + ip_hdr_length, offset);
	m->m_pkthdr.csum_flags &= ~CSUM_IP;
	return (m);
}
#endif /* INET */

#if defined(INET) || defined(INET6)
/*
 * Computes and inserts the TCP/UDP checksum in the mbuf m.
 * offset is the mbuf offset to the TCP/UDP header.
 * l4csum_field_offset is the offset to the checksum field relative to the
 * start of the TCP/UDP header.
 * udp is true for UDP and false for TCP.
 */
static void
if_tx_offload_csum_tcpudp(struct mbuf *m, uint16_t offset,
    uint16_t l4csum_field_offset, bool udp)
{
	uint16_t csum, field_total_offset, cklen;

	IF_TX_OFFLOAD_LOG(
	    "Compute TCP/UDP checksum with offset=%d, l4csum_field_offset=%d, udp=%d",
	    offset, l4csum_field_offset, udp);
	cklen = m->m_pkthdr.len - offset;
	csum = in_cksum_skip(m, offset + cklen, offset);
	if (udp && csum == 0)
		csum = 0xffff;

	field_total_offset = offset + l4csum_field_offset;
	if (m->m_len < (field_total_offset + sizeof(csum)))
		m_copyback(m, field_total_offset, sizeof(csum), &csum);
	else
		*(u_short *)mtodo(m, field_total_offset) = csum;
	m->m_pkthdr.csum_flags &= ~(CSUM_IP_UDP | CSUM_IP_TCP | CSUM_IP6_UDP |
	    CSUM_IP6_TCP);
}

#if defined(SCTP) || defined(SCTP_SUPPORT)
/*
 * Computes and inserts the SCTP checksum in the mbuf m.
 * offset is the mbuf offset to the SCTP header.
 */
static void
if_tx_offload_csum_sctp(struct mbuf *m, uint16_t offset)
{
	IF_TX_OFFLOAD_LOG("Compute SCTP checksum with offset=%d", offset);
	sctp_delayed_cksum(m, offset);
	m->m_pkthdr.csum_flags &= ~(CSUM_IP_SCTP | CSUM_IP6_SCTP);
}
#endif /* defined(SCTP) || defined(SCTP_SUPPORT) */
#endif /* defined(INET) || defined(INET6) */

/*
 * Performs the offload capabilities given by offload_req (e.g., compute and
 * insert checksums) for the packet given by the mbuf m.
 */
static int
if_tx_offload_perform(struct mbuf *m, uint32_t offload_req)
{
#if defined(INET) || defined(INET6)
	uint16_t offset, l4csum_field_offset;
#endif /* defined(INET) || defined(INET6) */

	IF_TX_OFFLOAD_LOG("csum_flags=%b, offload_req=%b",
	    m->m_pkthdr.csum_flags, CSUM_BITS, offload_req, CSUM_BITS);

#ifdef INET
	/* Check IP first. Compute and insert IPv4 header checksum. */
	if ((offload_req & CSUM_IP) != 0) {
		offset = m->m_pkthdr.offload_l3_hdr_offset;
		m = if_tx_offload_csum_ipv4(m, offset);
		if (m == NULL)
			return (ENOMEM);
	}
#endif /* INET */

#if defined(INET) || defined(INET6)
	/* Compute and insert transport header checksum. */
	offset = m->m_pkthdr.offload_l3_hdr_offset +
	    m->m_pkthdr.offload_l4_hdr_offset;
	if ((offload_req & (CSUM_IP_TCP | CSUM_IP6_TCP)) != 0) {
		l4csum_field_offset = offsetof(struct tcphdr, th_sum);
		if_tx_offload_csum_tcpudp(m, offset, l4csum_field_offset,
		    false);
	} else if ((offload_req & (CSUM_IP_UDP | CSUM_IP6_UDP)) != 0) {
		l4csum_field_offset = offsetof(struct udphdr, uh_sum);
		if_tx_offload_csum_tcpudp(m, offset, l4csum_field_offset,
		    true);
	}
#if defined(SCTP) || defined(SCTP_SUPPORT)
	else if ((offload_req & (CSUM_IP_SCTP | CSUM_IP6_SCTP)) != 0)
		if_tx_offload_csum_sctp(m, offset);
#endif /* defined(SCTP) || defined(SCTP_SUPPORT) */
#endif /* defined(INET) || defined(INET6) */

	return (0);
}

/*
 * Checks if offload capabilities requested by the mbuf m need to be performed
 * in software due to the lack of support from the interface (driver) ifp.
 */
static inline int
if_tx_offload_transmit(struct ifnet *ifp, struct mbuf *m)
{
	uint32_t offload_req;
	int error;

	IF_TX_OFFLOAD_LOG("Enter if_tx_offload_transmit for %s", ifp->if_xname);
	KASSERT((m->m_flags & M_PKTHDR) != 0,
	    ("Cannot transmit packet without an mbuf packet header"));

	/* determine the offload capabilities required to be performed here */
	offload_req = m->m_pkthdr.csum_flags & IF_TX_OFFLOAD_EXPECTED
	    & ~ifp->if_hwassist;
	if (offload_req == 0)
		return ((ifp->if_transmit_orig)(ifp, m));

	error = if_tx_offload_perform(m, offload_req);
	if (error != 0)
		return (error);
	return ((ifp->if_transmit_orig)(ifp, m));
}

/*
 * Called when interface capabilities may have changed. It checks if the
 * interface ifp supports all the expected offload capabilities. If not, it sets
 * ifp->if_transmit to if_tx_offload_transmit.
 */
void
if_tx_offload_caps_changed(struct ifnet *ifp)
{
	uint32_t mask;

	IF_TX_OFFLOAD_LOG("Enter if_tx_offload_caps_changed for %s",
	    ifp->if_xname);
	mask = (ifp->if_hwassist & IF_TX_OFFLOAD_EXPECTED) ^
	    IF_TX_OFFLOAD_EXPECTED;
	if (mask == 0) {
		IF_TX_OFFLOAD_LOG(
		    "Interface does support all expected offload capabilities.");
		if (if_gettransmitfn(ifp) == if_tx_offload_transmit) {
			IF_TX_OFFLOAD_LOG(
			    "Change if_transmit back to original if_transmit.");
			if_settransmitfn(ifp, ifp->if_transmit_orig);
		}
	} else {
		IF_TX_OFFLOAD_LOG(
		    "Interface doesn't support all expected offload capabilities. It misses: %b",
		    (uint32_t)mask, CSUM_BITS);
		if (if_gettransmitfn(ifp) != if_tx_offload_transmit) {
			IF_TX_OFFLOAD_LOG(
			    "Change if_transmit to if_tx_offload_transmit.");
			ifp->if_transmit_orig = if_gettransmitfn(ifp);
			if_settransmitfn(ifp, if_tx_offload_transmit);
		}
	}
}

static int
if_tx_offload_sysctl_expected_capabilities(SYSCTL_HANDLER_ARGS)
{
	struct sbuf sb;
	int error;

	sbuf_new_for_sysctl(&sb, NULL, 0, req);
	sbuf_printf(&sb, "%b", IF_TX_OFFLOAD_EXPECTED, CSUM_BITS);
	error = sbuf_finish(&sb);
	sbuf_delete(&sb);
	return (error);
}

SYSCTL_PROC(_net_offload, OID_AUTO, expected_capabilities,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, NULL, 0,
    if_tx_offload_sysctl_expected_capabilities, "A",
    "Expected offload capabilities");

static int
if_tx_offload_sysctl_interfaces(SYSCTL_HANDLER_ARGS)
{
	struct ifnet *ifp;
	struct sbuf sb;
	int error;

	sbuf_new_for_sysctl(&sb, NULL, 0, req);
	sbuf_printf(&sb, "\n%-16s%-16s%s\n", "Interface", "Software", "Which");

	IFNET_RLOCK();
	CK_STAILQ_FOREACH(ifp, &V_ifnet, if_link) {
		/* only active interfaces */
		if ((ifp->if_flags & IFF_UP) &&
		    (ifp->if_drv_flags & IFF_DRV_RUNNING)) {
			uint32_t mask;

			mask = (ifp->if_hwassist & IF_TX_OFFLOAD_EXPECTED) ^
			    IF_TX_OFFLOAD_EXPECTED;
			sbuf_printf(&sb, "%-16.15s%-16s%b\n", ifp->if_xname,
			    (if_gettransmitfn(ifp) == if_tx_offload_transmit ?
			     "yes" : "no"),
			    mask, CSUM_BITS);
		}
	}
	IFNET_RUNLOCK();

	error = sbuf_finish(&sb);
	sbuf_delete(&sb);
	return (error);
}

SYSCTL_PROC(_net_offload, OID_AUTO, interfaces,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, NULL, 0,
    if_tx_offload_sysctl_interfaces, "A",
    "List of active interfaces, indicating whether offload capabilities are performed in software and which");
