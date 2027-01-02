/*
 * Copyright (c) 2026 John F. Carr
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/param.h>
#include <sys/errno.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/mbuf.h>
#include <sys/systm.h>
#include <netgraph/ng_message.h>
#include <netgraph/netgraph.h>
#include <netgraph/ng_tty.h>
#include <netgraph/bluetooth/include/ng_h4.h>
#include <netgraph/bluetooth/include/ng_hci.h>

/*
 * This module implements the "H4" protocol, named after its
 * position in an older version of the Bluetooth standard.
 * In recent versions it is volume 4 part A "UART Transport
 * Layer".
 *
 * This protocol does not tolerate errors such as would be
 * caused by a FIFO overflow.  The standard also defines an
 * error-tolerant protocol ("H5") with synchronization bytes
 * to run over lines without RTS/CTS flow control.  This module
 * does not implement the error-tolerant protocol.  Whoever
 * instantiates the module needs to set the terminal to a bit
 * rate that will avoid overruns, or enable hardware flow control.
 *
 * According to the standard, if the host detects an error it
 * should send HCI_Reset.  This module sends the command,
 * discards data until a response is seen, and passes the
 * response to the upstream node.  It is up to the rest of the
 * Bluetooth stack to deal with an unplanned reset.
 */

struct ng_h4_priv;

static	ng_constructor_t ng_h4_constructor;
static	ng_shutdown_t ng_h4_shutdown;
static	ng_newhook_t ng_h4_newhook;
static	ng_connect_t ng_h4_connect;
static	ng_rcvmsg_t ng_h4_rcvmsg;
static	ng_rcvdata_t ng_h4_rcvdata;
static	ng_disconnect_t ng_h4_disconnect;

static int ng_h4_consume_data(struct ng_h4_priv *priv);
static void ng_h4_drop_incoming(struct ng_h4_priv *priv);
static int ng_h4_reset_device(struct ng_h4_priv *priv);

/*
 * There are seven states for processing data received from the tty.
 * Each state knows how many bytes must be accumulated before the
 * next state transition.  This is stored in priv->expected.  The
 * count includes the message type byte.
 */
enum state {
	H4_IDLE,      /* waiting for type byte */
	H4_RESYNC,    /* waiting for command complete to resync */
	/* H4_01 omitted because it is outbound only */
	H4_02,        /* waiting for ACL data header */
	H4_03,        /* waiting for SCO data header */
	H4_04,        /* waiting for event header */
	H4_05,        /* ISO data, not yet supported upstream */
	H4_PAYLOAD    /* waiting for complete message */
};

struct ng_h4_priv {
	struct mbuf *mbuf;		/* mbuf chain from tty */
	hook_p drv_hook;
	hook_p tty_hook;
	uint64_t rx_bytes;		/* total bytes from tty */
	enum state state;
	int expected;			/* always positive */
	int available;			/* bytes in mbuf chain above */
	unsigned int tx_packets;	/* complete packets to device */
	unsigned int rx_packets;	/* complete packets to stack */
	unsigned int by_type[4];	/* message types 2-5 received */
	unsigned int tty_errors;
	unsigned int drv_errors;
	unsigned int proto_errors;
	unsigned int toobig;
	unsigned char tty_header[5];	/* last complete header from tty */
};

static struct ng_type h4_node_type = {
	.version =	NG_ABI_VERSION,
	.name =		NG_H4_NODE_TYPE,
	.constructor =	ng_h4_constructor,
	.rcvmsg =	ng_h4_rcvmsg,
	.shutdown =	ng_h4_shutdown,
	.newhook =	ng_h4_newhook,
	.connect =	ng_h4_connect,
	.rcvdata =	ng_h4_rcvdata,
	.disconnect =	ng_h4_disconnect,
};

NETGRAPH_INIT(h4, &h4_node_type);

static int
ng_h4_constructor(node_p node)
{
	/* Entered with reference count 1 */
	/* Allocate a node-private data structure */
	struct ng_h4_priv *priv;

	priv = malloc(sizeof(struct ng_h4_priv), M_NETGRAPH,
	    M_WAITOK | M_ZERO);
	priv->mbuf = NULL;
	priv->drv_hook = NULL;
	priv->tty_hook = NULL;
	priv->state = H4_IDLE;
	priv->expected = 1;
	NG_NODE_SET_PRIVATE(node, priv);
	return (0);
}

static int
ng_h4_newhook(node_p node, hook_p hook, const char *name)
{
	struct ng_h4_priv *priv = NG_NODE_PRIVATE(node);
	int error = 0;

	/* This driver has two hooks with well known names. */
	if (strcmp(name, NG_H4_DRV_HOOK) == 0) {
		if (priv->drv_hook == NULL)
			priv->drv_hook = hook;
		else
			error = EISCONN;
	} else if (strcmp(name, NG_H4_TTY_HOOK) == 0) {
		if (priv->tty_hook == NULL) {
			priv->tty_hook = hook;
			/*
			 * Make sure the hook is not invoked with the
			 * tty lock held.
			 */
			NG_HOOK_FORCE_QUEUE(hook);
		} else {
			error = EISCONN;
		}
	} else {
		error = EINVAL;
	}
	return (error);
}

static const char *
state_str(enum state state)
{
	const char *ret;

	switch (state) {
	case H4_IDLE:
		ret = "idle";
		break;
	case H4_RESYNC:
		ret = "resyncing";
		break;
	case H4_02:
		ret = "reading ACL data header";
		break;
	case H4_03:
		ret = "reading SCO data header";
		break;
	case H4_04:
		ret = "reading event header";
		break;
	case H4_05:
		ret = "reading ISO data header";
		break;
	case H4_PAYLOAD:
		ret = "reading data";
		break;
	default:
		ret = "unknown";
		break;
	}
	return (ret);
}

static struct ng_mesg *
ng_h4_generic_message(struct ng_h4_priv *priv, struct ng_mesg *msg, int *error)
{
	struct ng_mesg *rsp = NULL;
	int length;

	switch (msg->header.cmd) {
	case NGM_TEXT_STATUS:
		NG_MKRESPONSE(rsp, msg, NG_TEXTRESPONSE, M_NOWAIT);
		if (rsp == NULL) {
			*error = ENOMEM;
		} else {
			length = snprintf(rsp->data, NG_TEXTRESPONSE,
			    "state %s (%d of %d bytes)\n"
			    "received %u (%ju bytes) %u ACL %u SCO "
			    "%u EVT %u ISO\n"
			    "sent %u\n"
			    "errors %u tty %u drv %u proto %u toobig\n",
			    state_str(priv->state),
			    priv->available, priv->expected,
			    priv->rx_packets, (uintmax_t)priv->rx_bytes,
			    priv->by_type[0], priv->by_type[1],
			    priv->by_type[2], priv->by_type[3],
			    priv->tx_packets,
			    priv->tty_errors, priv->drv_errors,
			    priv->proto_errors, priv->toobig);
			rsp->header.arglen = min(length + 1, NG_TEXTRESPONSE);
		}
		break;
	default:
		*error = EINVAL;
		break;
	}
	return (rsp);
}

static int
ng_h4_rcvmsg(node_p node, item_p item, hook_p lasthook)
{
	struct ng_mesg *msg = NULL, *rsp = NULL;
	struct ng_h4_priv *priv = NG_NODE_PRIVATE(node);
	int error = 0;

	NGI_GET_MSG(item, msg);

	if (msg->header.typecookie == NGM_GENERIC_COOKIE) {
		rsp = ng_h4_generic_message(priv, msg, &error);
	} else {
		error = EINVAL;
	}
	NG_RESPOND_MSG(error, node, item, rsp);
	NG_FREE_MSG(msg);
	return (error);
}

static int
ng_h4_shutdown(node_p node)
{
	struct ng_h4_priv *priv = NG_NODE_PRIVATE(node);

	/* "undo all the things we did on creation" */
	if (priv != NULL) {
		ng_h4_drop_incoming(priv);
		NG_NODE_SET_PRIVATE(node, NULL);
		free(priv, M_NETGRAPH);
	}
	NG_NODE_UNREF(node);
	return (0);
}

static int
ng_h4_connect(hook_p hook)
{
	node_p node = NG_HOOK_NODE(hook);
	struct ng_h4_priv *priv = NG_NODE_PRIVATE(node);
	struct ng_mesg *msg;
	int error = 0;
	int hotchar;

	if (hook == priv->tty_hook) {
		NG_MKMESSAGE(msg, NGM_TTY_COOKIE, NGM_TTY_SET_HOTCHAR,
		    sizeof(hotchar), M_NOWAIT);
		if (msg == NULL) {
			error = ENOMEM;
		} else {
			/* Only one command is ever sent over this hook. */
			msg->header.token = 0;
			hotchar = -1;
			bcopy(&hotchar, msg->data, sizeof(hotchar));
			NG_SEND_MSG_ID(error, node, msg,
			    NG_NODE_ID(NG_PEER_NODE(hook)), 0);
		}
	}
	return (error);
}

static int
ng_h4_rcvdata(hook_p hook, item_p item)
{
	node_p node = NG_HOOK_NODE(hook);
	struct ng_h4_priv *priv = NG_NODE_PRIVATE(node);
	struct mbuf *m;
	u_int length;
	int error = 0;

	if (priv->tty_hook == NULL || priv->drv_hook == NULL) {
		NG_FREE_ITEM(item);
		error = ESHUTDOWN;
	} else if (hook == priv->tty_hook) {
		NGI_GET_M(item, m); /* take ownership */
		NG_FREE_ITEM(item);
		item = NULL;
		length = m_length(m, NULL);
		priv->rx_bytes += length;
		if (priv->mbuf != NULL) {
			m_catpkt(priv->mbuf, m);
			priv->available += length;
		} else {
			priv->mbuf = m;
			priv->available = length;
		}
		while (priv->available >= priv->expected)
			error = ng_h4_consume_data(priv);
	} else if (hook == priv->drv_hook) {
		/* pass on the whole item */
		NG_FWD_ITEM_HOOK(error, item, priv->tty_hook);
		if (error == 0)
			++priv->tx_packets;
	} else {
		NG_FREE_ITEM(item);
		error = EINVAL;
	}
	return (error);
}

static int
ng_h4_disconnect(hook_p hook)
{
	node_p node = NG_HOOK_NODE(hook);
	struct ng_h4_priv *priv = NG_NODE_PRIVATE(node);

	if (hook == priv->tty_hook) {
		priv->tty_hook = NULL;
		ng_h4_drop_incoming(priv);
	} else if (hook == priv->drv_hook) {
		priv->drv_hook = NULL;
	}
	/* Ignore removal of unknown hooks. */

	/* Follow the example of ng_sample.c here. */
	if (NG_NODE_NUMHOOKS(node) == 0 && NG_NODE_IS_VALID(node))
		ng_rmnode_self(node);

	return (0);
}

static void
ng_h4_error(struct ng_h4_priv *priv, const char *type,
    unsigned int *count, int code)
{
	unsigned int total = ++*count;

	/* warn every power of 2 errors */
	if ((total & (total - 1)) == 0)
		printf("ng_h4: %s error count %u (code %d) {%5D}\n",
		    type, total, code, priv->tty_header, " ");
}

static void
transition(struct ng_h4_priv *priv, enum state state, int expected)
{
	/*
	 * Although the header format can indicate up to 65535 bytes
	 * of data, plus the type byte and header, the variable
	 * length part of a message is not expected to exceed 1021
	 * bytes.
	 */
	if (expected > 1026)
		ng_h4_error(priv, "too big", &priv->toobig, expected);
	priv->state = state;
	priv->expected = expected;
}

static void
ng_h4_discard_one(struct ng_h4_priv *priv, struct mbuf *m)
{
	m_adj(m, 1);
	/* Avoid a long list of empty mbufs at the start of a chain. */
	if (--priv->available == 0) {
		m_freem(m);
		priv->mbuf = NULL;
	} else if ((priv->mbuf = m_pullup(m, 1)) == NULL) {
		priv->available = 0;
	}
}

/*
 * Called when a complete message from the tty has been assembled.
 * Both hooks are known to be non-NULL.
 */
static int
ng_h4_forward_upstream(struct ng_h4_priv *priv)
{
	struct mbuf *m = priv->mbuf, *rest;
	int error = 0;

	/* Count packets received, not packets successfully forwarded. */
	++priv->rx_packets;

	if (priv->available > priv->expected) {
		rest = m_split(m, priv->expected, M_NOWAIT);
		if (rest == NULL) {
			/* Out of memory, drop the message */
			m_fixhdr(m);
			m_adj(m, priv->expected);
			rest = m;
			m = NULL;
			error = ENOBUFS;
		}
		priv->mbuf = rest;
		priv->available = m_length(rest, NULL);
	} else {
		priv->mbuf = NULL;
		priv->available = 0;
	}

	if (m != NULL) {
		/*
		 * The recipient of this message expects a
		 * non-empty first mbuf.
		 */
		m = m_pullup(m, 1);
		if (m == NULL) {
			error = ENOBUFS;
		} else {
			NG_SEND_DATA_ONLY(error, priv->drv_hook, m);
		}
	}

	if (error != 0)
		ng_h4_error(priv, "driver write", &priv->drv_errors, error);

	return (error);
}

/*
 * Called when the amount of data available is what the state
 * machine said it wanted.  This function must either consume
 * data or increase the amount of expected data.
 * The caller has checked that both hooks are non-NULL.
 */
static int
ng_h4_consume_data(struct ng_h4_priv *priv)
{
	struct mbuf *m = priv->mbuf;
	int type;
	int error = 0;
	unsigned char data[5];

	/*
	 * Make sure all data to be inspected by the loop
	 * below (up to 5 bytes) is contiguous.  m_pullup
	 * can fail so use m_copydata.
	 */
	bzero(data, sizeof(data));
	m_copydata(m, 0, min(priv->available, 5), data);

	switch (priv->state) {
	case H4_IDLE:
		/* A message always starts at offset 0. */
		type = data[0];
		switch (type) {
		case NG_HCI_CMD_PKT:
		default:
			ng_h4_discard_one(priv, m);
			ng_h4_error(priv, "protocol", &priv->proto_errors,
			    type);
			if (ng_h4_reset_device(priv) == 0)
				transition(priv, H4_RESYNC, 3);
			error = EINVAL;
			break;
		case NG_HCI_ACL_DATA_PKT:
			transition(priv, H4_02, 5);
			break;
		case NG_HCI_SCO_DATA_PKT:
			transition(priv, H4_03, 4);
			break;
		case NG_HCI_EVENT_PKT:
			transition(priv, H4_04, 3);
			break;
		case 0x05: /* ISO data, unsupported at higher levels */
			transition(priv, H4_05, 5);
			break;
		}
		break;
	case H4_02:
		++priv->by_type[0];
		bcopy(data, priv->tty_header, sizeof(priv->tty_header));
		transition(priv, H4_PAYLOAD, 5 + data[3] + (data[4] << 8));
		break;
	case H4_03:
		++priv->by_type[1];
		bcopy(data, priv->tty_header, sizeof(priv->tty_header));
		transition(priv, H4_PAYLOAD, 4 + data[3]);
		break;
	case H4_04:
		++priv->by_type[2];
		bcopy(data, priv->tty_header, sizeof(priv->tty_header));
		transition(priv, H4_PAYLOAD, 3 + data[2]);
		break;
	case H4_05:
		++priv->by_type[3];
		bcopy(data, priv->tty_header, sizeof(priv->tty_header));
		transition(priv,
		    H4_PAYLOAD, 5 + data[3] + ((data[4] & 0x3f) << 8));
		break;
	case H4_PAYLOAD:
		error = ng_h4_forward_upstream(priv);
		transition(priv, H4_IDLE, 1);
		break;
	case H4_RESYNC:
		bcopy(data, priv->tty_header, sizeof(priv->tty_header));
		/*
		 * Discard everything until a command complete event
		 * indicating 4 bytes of data.  This is intended to
		 * match reset command complete (?? 03 0c 00) but may
		 * match others.
		 */
		if (data[0] == NG_HCI_EVENT_PKT &&
		    data[1] == NG_HCI_EVENT_COMMAND_COMPL &&
		    data[2] == 0x04) {
			transition(priv, H4_PAYLOAD, 3 + data[2]);
		} else {
			ng_h4_discard_one(priv, m);
		}
		error = 0;
		break;
	default:
		/* This should never happen and could be a panic. */
		printf("ng_h4: invalid state %d\n", (int)priv->state);
		ng_h4_discard_one(priv, m);
		transition(priv, H4_IDLE, 1);
		error = EILSEQ;
		break;
	}
	return (error);
}

static void
ng_h4_drop_incoming(struct ng_h4_priv *priv)
{
	if (priv->mbuf != NULL) {
		m_freem(priv->mbuf);
		priv->mbuf = NULL;
	}
	priv->available = 0;
	transition(priv, H4_IDLE, 1);
}

static int
ng_h4_reset_device(struct ng_h4_priv *priv)
{
	static const char reset_cmd[4] = { 0x01, 0x03, 0x0c, 0x00 };
	struct mbuf *m;
	int error;

	if (priv->tty_hook == NULL) {
		error = ESHUTDOWN;
	} else {
		m = m_gethdr(M_NOWAIT, MT_DATA);
		if (m == NULL) {
			error = ENOBUFS;
		} else {
			bcopy(reset_cmd, mtod(m, char *), sizeof(reset_cmd));
			m->m_len = sizeof(reset_cmd);
			m->m_pkthdr.len = sizeof(reset_cmd);
			NG_SEND_DATA_ONLY(error, priv->tty_hook, m);
		}
	}
	if (error == 0)
		++priv->tx_packets;
	else
		ng_h4_error(priv, "tty write", &priv->tty_errors, error);
	return (error);
}
