/*
 * Copyright (c) 2026 Timo Voelker
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef _NET_IF_TX_OFFLOAD_H_
#define _NET_IF_TX_OFFLOAD_H_

#include "opt_inet6.h"
#include "opt_inet.h"
#include "opt_sctp.h"

struct ifnet;
struct mbuf;

#ifdef INET
#if defined(SCTP) || defined(SCTP_SUPPORT)
#define IF_TX_OFFLOAD_EXPECTED4 (CSUM_IP | CSUM_IP_UDP | CSUM_IP_TCP | CSUM_IP_SCTP)
#else
#define IF_TX_OFFLOAD_EXPECTED4 (CSUM_IP | CSUM_IP_UDP | CSUM_IP_TCP)
#endif /* defined(SCTP) || defined(SCTP_SUPPORT) */
#else
#define IF_TX_OFFLOAD_EXPECTED4 0
#endif /* INET */

#ifdef INET6
#if defined(SCTP) || defined(SCTP_SUPPORT)
#define IF_TX_OFFLOAD_EXPECTED6 (CSUM_IP6_UDP | CSUM_IP6_TCP | CSUM_IP6_SCTP)
#else
#define IF_TX_OFFLOAD_EXPECTED6 (CSUM_IP6_UDP | CSUM_IP6_TCP)
#endif /* defined(SCTP) || defined(SCTP_SUPPORT) */
#else
#define IF_TX_OFFLOAD_EXPECTED6 0
#endif /* INET6 */

#define IF_TX_OFFLOAD_EXPECTED (IF_TX_OFFLOAD_EXPECTED4 | IF_TX_OFFLOAD_EXPECTED6)

void if_tx_offload_caps_changed(struct ifnet *);

#endif /* !_NET_IF_TX_OFFLOAD_H_ */
