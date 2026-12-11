/*	$NetBSD: dev_net.c,v 1.23 2008/04/28 20:24:06 martin Exp $	*/

/*-
 * Copyright (c) 1997 The NetBSD Foundation, Inc.
 * All rights reserved.
 *
 * This code is derived from software contributed to The NetBSD Foundation
 * by Gordon W. Ross.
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
 * THIS SOFTWARE IS PROVIDED BY THE NETBSD FOUNDATION, INC. AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
 * TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

/*-
 * This module implements a "raw device" interface suitable for
 * use by the stand-alone I/O library NFS code.  This interface
 * does not support any "block" access, and exists only for the
 * purpose of initializing the network interface, getting boot
 * parameters, and performing the NFS mount.
 *
 * At open time, this does:
 *
 * find interface      - netif_open()
 * RARP for IP address - rarp_getipaddress()
 * RPC/bootparams      - callrpc(d, RPC_BOOTPARAMS, ...)
 * RPC/mountd          - nfs_mount(sock, ip, path)
 *
 * the root file handle from mountd is saved in a global
 * for use by the NFS open code (NFS/lookup).
 */

#include <sys/param.h>
#include <sys/socket.h>
#include <sys/stdarg.h>

#include <net/if.h>
#include <netinet/in.h>
#include <netinet/in_systm.h>

#include <stand.h>
#include <stddef.h>
#include <string.h>
#include <net.h>
#include <netif.h>
#include <bootp.h>
#include <bootparam.h>

#include "dev_net.h"
#include "bootstrap.h"

#ifndef NETPROTO_DEFAULT
# define NETPROTO_DEFAULT NET_NFS
#endif

static char *netdev_name;
static int netdev_unit;
static int netdev_sock = -1;
static int netdev_opens;

static int	net_init(void);
static int	net_open(struct open_file *, ...);
static int	net_close(struct open_file *);
static void	net_cleanup(void);
static void	net_switch(struct devdesc *);
static int	net_strategy(void *, int, daddr_t, size_t, char *, size_t *);
static int	net_print(int);
static bool	net_match(struct devsw *, const char *);
static int	net_parsedev(struct devdesc **, const char *, const char **);

static int net_getparams(int sock);
static void net_setparams(int sock);

struct devsw netdev = {
	.dv_name = "net",
	.dv_type = DEVT_NET,
	.dv_init = net_init,
	.dv_strategy = net_strategy,
	.dv_open = net_open,
	.dv_close = net_close,
	.dv_ioctl = noioctl,
	.dv_print = net_print,
	.dv_cleanup = net_cleanup,
	.dv_match = net_match,
	.dv_parsedev = net_parsedev,
};

static struct uri_scheme {
	const char *scheme;
	int proto;
} uri_schemes[] = {
	{ "tftp:/", NET_TFTP },
	{ "nfs:/", NET_NFS },
};

/*
 * Bare scheme names (no trailing ":/") for matching "tftp[N]://host/path"
 * and "nfs[N]://host/path" devspecs -- see net_match()/net_parsedev(). Kept
 * separate from uri_schemes[] above: that table matches net_parse_rootpath()'s
 * DHCP-rootpath grammar, which never has a unit digit between the scheme
 * name and the colon.
 */
static struct net_uri_scheme {
	const char *name;
	int proto;
} net_uri_schemes[] = {
	{ "tftp", NET_TFTP },
	{ "nfs", NET_NFS },
};

/*
 * URI devspecs carry their server with the device rather than changing
 * rootip globally.  struct devdesc must remain first for the libsa ABI.
 */
struct net_devdesc {
	struct devdesc dd;
	struct in_addr server;
	uint16_t port;
	bool has_server;
};

static int
net_init(void)
{

	return (0);
}

/*
 * Called by devopen after it sets f->f_dev to our devsw entry.
 * This opens the low-level device and sets dev->d_opendata.
 * This is declared with variable arguments...
 */
static int
net_open(struct open_file *f, ...)
{
	va_list args;
	struct devdesc *dev;
	const char *devname;	/* Device part of file name (or NULL). */
	int error = 0;

	va_start(args, f);
	dev = va_arg(args, struct devdesc *);
	va_end(args);

	devname = dev->d_dev->dv_name;
	net_switch(dev);

	/* On first open, do netif open, mount, etc. */
	if (netdev_opens == 0) {
		/* Find network interface. */
		if (netdev_sock < 0) {
			netdev_sock = netif_open(dev);
			if (netdev_sock < 0) {
				printf("%s: netif_open() failed\n", __func__);
				return (ENXIO);
			}
			netdev_name = strdup(devname);
			netdev_unit = dev->d_unit;
			DEBUG_PRINTF(1,("%s: netif_open() succeeded %#x\n",
				__func__, rootip.s_addr));
		}
		/*
		 * If network params were not set by netif_open(), try to get
		 * them via bootp, rarp, etc.
		 */
		if (rootip.s_addr == 0) {
			/* Get root IP address, and path, etc. */
			error = net_getparams(netdev_sock);
			if (error) {
				/* getparams makes its own noise */
				free(netdev_name);
				netif_close(netdev_sock);
				netdev_sock = -1;
				return (error);
			}
		}
		net_setparams(netdev_sock);
	}
	netdev_opens++;
	dev->d_opendata = &netdev_sock;
	return (error);
}

/*
 * Matches "netN:[/path]" (dv_name) as well as "tftp[N]://host/path" and
 * "nfs[N]://host/path" -- see net_parsedev(). dv_match replaces the default
 * dv_name-prefix check entirely, so both forms have to be handled here.
 */
static bool
net_match(struct devsw *dv, const char *devspec)
{
	size_t i;

	if (strncmp(devspec, dv->dv_name, strlen(dv->dv_name)) == 0)
		return (true);
	for (i = 0; i < nitems(net_uri_schemes); i++) {
		if (strncmp(devspec, net_uri_schemes[i].name,
		    strlen(net_uri_schemes[i].name)) == 0)
			return (true);
	}
	return (false);
}

/*
 * "netN:[/path]" uses whatever netproto net_parse_rootpath() last set.
 * "tftp[N]://host/path" / "nfs[N]://host/path" instead force netproto to
 * match the scheme, so one boot can fetch one file over TFTP and another
 * over NFS regardless of the root-mount default -- e.g. an EFI initmd
 * fetch (see maybe_download_initmd()) advertised as a tftp:// URL, on a
 * box whose root is NFS-mounted. The optional unit digit works exactly
 * like efihttp_parsedev()'s "httpN://"; callers that know which NIC they
 * mean (e.g. via boot_nic_unit()) should embed it, since a bare, unitless
 * form defaults to unit 0 and net_open() opens whatever unit it's given.
 *
 * URI hosts must be numeric IPv4 addresses because libsa has no DNS resolver.
 * TFTP also accepts an explicit port; NFS ports are discovered through
 * rpcbind, so an explicit NFS port is rejected rather than ignored.
 */
static int
net_parsedev(struct devdesc **idev, const char *devspec, const char **path)
{
	struct net_devdesc *dev;
	struct devdesc *base;
	char *host;
	const char *np;
	size_t i, len;
	int unit, port, err;
	n_long addr;

	for (i = 0; i < nitems(net_uri_schemes); i++) {
		len = strlen(net_uri_schemes[i].name);
		if (strncmp(devspec, net_uri_schemes[i].name, len) != 0)
			continue;
		err = parse_uri(devspec + len, &unit, &host, &port, path);
		if (err != 0)
			return (err);
		addr = inet_addr(host);
		free(host);
		if (addr == htonl(INADDR_NONE) || port < 0 || port > 65535)
			return (EINVAL);
		/* NFS discovers its service ports through rpcbind. */
		if (net_uri_schemes[i].proto == NET_NFS && port != 0)
			return (EINVAL);
		dev = calloc(1, sizeof(*dev));
		if (dev == NULL)
			return (ENOMEM);
		dev->dd.d_unit = unit;
		dev->server.s_addr = addr;
		dev->port = port;
		dev->has_server = true;
		netproto = net_uri_schemes[i].proto;
		*idev = &dev->dd;
		return (0);
	}

	np = devspec + strlen(netdev.dv_name);
	err = default_parsedev(&base, np, path);
	if (err != 0)
		return (err);
	dev = calloc(1, sizeof(*dev));
	if (dev == NULL) {
		free(base);
		return (ENOMEM);
	}
	dev->dd = *base;
	free(base);
	*idev = &dev->dd;
	return (0);
}

bool
net_get_endpoint(struct devdesc *dev, uint32_t *server, uint16_t *port)
{
	struct net_devdesc *ndev;

	/* Other network devsw implementations use their own, smaller devdesc. */
	if (dev == NULL || dev->d_dev == NULL ||
	    dev->d_dev->dv_parsedev != netdev.dv_parsedev)
		return (false);
	ndev = (struct net_devdesc *)dev;
	if (!ndev->has_server)
		return (false);
	if (server != NULL)
		*server = ndev->server.s_addr;
	if (port != NULL)
		*port = ndev->port;
	return (true);
}

/*
 * Configure a network interface without opening a file on it.  This is used
 * by consumers which need DHCP configuration before switching to a firmware
 * network protocol.
 */
int
net_configure(struct devdesc *dev)
{
	int error;

	net_switch(dev);
	if (netdev_sock >= 0)
		return (0);

	netdev_sock = netif_open(dev);
	if (netdev_sock < 0)
		return (ENXIO);

	error = 0;
	if (rootip.s_addr == 0)
		error = net_getparams(netdev_sock);
	if (error == 0)
		net_setparams(netdev_sock);
	if (error != 0) {
		netif_close(netdev_sock);
		netdev_sock = -1;
		return (error);
	}

	netdev_name = strdup(dev->d_dev->dv_name);
	if (netdev_name == NULL) {
		netif_close(netdev_sock);
		netdev_sock = -1;
		return (ENOMEM);
	}
	netdev_unit = dev->d_unit;
	return (error);
}

void
net_deconfigure(void)
{

	net_cleanup();
}

static int
net_close(struct open_file *f)
{
	struct devdesc *dev;

	DEBUG_PRINTF(2,("%s: opens=%d\n", __func__, netdev_opens));

	dev = f->f_devdata;
	dev->d_opendata = NULL;

	return (0);
}

static void
net_cleanup(void)
{

	if (netdev_sock >= 0) {
		DEBUG_PRINTF(1,("%s: calling netif_close()\n", __func__));
		rootip.s_addr = 0;
		free(netdev_name);
		netif_close(netdev_sock);
		netdev_sock = -1;
		netdev_opens = 0;
	}
}

/*
 * Close the open interface if dev names a different one.  The cached DHCP
 * lease goes too: bootp() would ask the new interface's server to renew it.
 */
static void
net_switch(struct devdesc *dev)
{

	if (netdev_sock < 0)
		return;
	if (strcmp(dev->d_dev->dv_name, netdev_name) == 0 &&
	    dev->d_unit == netdev_unit)
		return;
	net_cleanup();
	free(bootp_response);
	bootp_response = NULL;
	bootp_response_size = 0;
}

static int
net_strategy(void *devdata, int rw, daddr_t blk, size_t size, char *buf,
    size_t *rsize)
{

	return (EIO);
}

#define SUPPORT_BOOTP

/*
 * Get info for NFS boot: our IP address, our hostname,
 * server IP address, and our root path on the server.
 * There are two ways to do this:  The old, Sun way,
 * and the more modern, BOOTP way. (RFC951, RFC1048)
 *
 * The default is to use the Sun bootparams RPC
 * (because that is what the kernel will do).
 * MD code can make try_bootp initialied data,
 * which will override this common definition.
 */
#ifdef	SUPPORT_BOOTP
int try_bootp = 1;
#endif

extern n_long ip_convertaddr(char *p);

static int
net_getparams(int sock)
{
	char buf[MAXHOSTNAMELEN];
	const char *val;
	n_long rootaddr, smask;

#ifdef	SUPPORT_BOOTP
	/*
	 * Try to get boot info using BOOTP.  If we succeed, then
	 * the server IP address, gateway, and root path will all
	 * be initialized.  If any remain uninitialized, we will
	 * use RARP and RPC/bootparam (the Sun way) to get them.
	 */
	if (try_bootp)
		bootp(sock);
	if (myip.s_addr != 0)
		goto exit;
	DEBUG_PRINTF(1,("%s: BOOTP failed, trying RARP/RPC...\n", __func__));
#endif

	/*
	 * Use RARP to get our IP address.  This also sets our
	 * netmask to the "natural" default for our address.
	 */
	if (rarp_getipaddress(sock)) {
		printf("%s: RARP failed\n", __func__);
		return (EIO);
	}
	printf("%s: client addr: %s\n", __func__, inet_ntoa(myip));

	/* Get our hostname, server IP address, gateway. */
	if (bp_whoami(sock)) {
		printf("%s: bootparam/whoami RPC failed\n", __func__);
		return (EIO);
	}
	DEBUG_PRINTF(1,("%s: client name: %s\n", __func__, hostname));

	/*
	 * Ignore the gateway from whoami (unreliable).
	 * Use the "gateway" parameter instead.
	 */
	smask = 0;
	gateip.s_addr = 0;
	if (bp_getfile(sock, "gateway", &gateip, buf) == 0) {
		/* Got it!  Parse the netmask. */
		smask = ip_convertaddr(buf);
	}
	if (smask) {
		netmask = smask;
		DEBUG_PRINTF(1,("%s: subnet mask: %s\n", __func__,
			intoa(netmask)));
	}
	if (gateip.s_addr)
		DEBUG_PRINTF(1,("%s: net gateway: %s\n", __func__,
			inet_ntoa(gateip)));

	/* Get the root server and pathname. */
	if (bp_getfile(sock, "root", &rootip, rootpath)) {
		printf("%s: bootparam/getfile RPC failed\n", __func__);
		return (EIO);
	}
exit:
	if ((val = getenv("dhcp.root-path")) != NULL)
		strlcpy(rootpath, val, sizeof(rootpath));
	if ((rootaddr = net_parse_rootpath()) != htonl(INADDR_NONE))
		rootip.s_addr = rootaddr;

	DEBUG_PRINTF(1,("%s: proto: %d\n", __func__, netproto));
	DEBUG_PRINTF(1,("%s: server addr: %s\n", __func__, inet_ntoa(rootip)));
	DEBUG_PRINTF(1,("%s: server port: %d\n", __func__, rootport));
	DEBUG_PRINTF(1,("%s: server path: %s\n", __func__, rootpath));

	return (0);
}

static void
net_setparams(int sock)
{
	struct iodesc *d;

	/*
	 * Set the variables required by the kernel's nfs_diskless mechanism.
	 */
	d = socktodesc(sock);
	/*
	 * d->myip is only ever set as a side effect of net_getparams()'s own
	 * bootp() call, above -- which is skipped whenever myip/rootip are
	 * already known globally (e.g. an earlier, separate net_configure()
	 * call already resolved them on a different socket, as
	 * maybe_download_initmd() does before find_currdev() runs). Without
	 * this, that skip leaves this socket's own myip at its allocated
	 * 0.0.0.0, so every packet it sends carries that as its source IP --
	 * indistinguishable from a real 0.0.0.0 request, but nothing a
	 * server can usefully reply to.
	 */
	d->myip = myip;
	setenv("boot.netif.hwaddr", ether_sprintf(d->myea), 1);
	setenv("boot.netif.ip", inet_ntoa(myip), 1);
	setenv("boot.netif.netmask", intoa(netmask), 1);
	setenv("boot.netif.gateway", inet_ntoa(gateip), 1);
	setenv("boot.netif.server", inet_ntoa(rootip), 1);
	if (netproto == NET_TFTP) {
		setenv("boot.tftproot.server", inet_ntoa(rootip), 1);
		setenv("boot.tftproot.path", rootpath, 1);
	} else if (netproto == NET_NFS) {
		setenv("boot.nfsroot.server", inet_ntoa(rootip), 1);
		setenv("boot.nfsroot.path", rootpath, 1);
	}
	if (intf_mtu != 0) {
		char mtu[16];

		snprintf(mtu, sizeof(mtu), "%u", intf_mtu);
		setenv("boot.netif.mtu", mtu, 1);
	}

	DEBUG_PRINTF(1,("%s: netproto=%d\n", __func__, netproto));
}

static int
net_print(int verbose)
{
	struct netif_driver *drv;
	int i, d, cnt;
	int ret = 0;

	if (netif_drivers[0] == NULL)
		return (ret);

	printf("%s devices:", netdev.dv_name);
	if ((ret = pager_output("\n")) != 0)
		return (ret);

	cnt = 0;
	for (d = 0; netif_drivers[d]; d++) {
		drv = netif_drivers[d];
		for (i = 0; i < drv->netif_nifs; i++) {
			printf("\t%s%d:", netdev.dv_name, cnt++);
			if (verbose) {
				printf(" (%s%d)", drv->netif_bname,
				    drv->netif_ifs[i].dif_unit);
			}
			if ((ret = pager_output("\n")) != 0)
				return (ret);
		}
	}
	return (ret);
}

bool
is_tftp(void)
{
    return (netproto == NET_TFTP);
}

/*
 * Parses the rootpath if present
 *
 * The rootpath format can be in the form
 * <scheme>://ip[:port]/path
 * <scheme>:/path
 *
 * For compatibility with previous behaviour it also accepts as an NFS scheme
 * ip:/path
 * /path
 *
 * If an ip is set it returns it in network byte order.
 * The default scheme defined in the global netproto, if not set it defaults to
 * NFS.
 * It leaves just the pathname in the global rootpath.
 */
uint32_t
net_parse_rootpath(void)
{
	n_long addr = 0;
	size_t i;
	char ip[FNAME_SIZE];
	char *ptr, *portp, *val;

	netproto = NET_NONE;

	for (i = 0; i < nitems(uri_schemes); i++) {
		if (strncmp(rootpath, uri_schemes[i].scheme,
		    strlen(uri_schemes[i].scheme)) != 0)
			continue;

		netproto = uri_schemes[i].proto;
		break;
	}
	ptr = rootpath;
	/* Fallback for compatibility mode */
	if (netproto == NET_NONE) {
		netproto = NETPROTO_DEFAULT;
		(void)strsep(&ptr, ":");
		if (ptr != NULL) {
			addr = inet_addr(rootpath);
			DEBUG_PRINTF(1,("rootpath=%s addr=%#x\n",
				rootpath, addr));
			bcopy(ptr, rootpath, strlen(ptr) + 1);
		}
	} else {
		ptr += strlen(uri_schemes[i].scheme);
		if (*ptr == '/') {
			/* we are in the form <scheme>://, we do expect an ip */
			ptr++;
			portp = val = strchr(ptr, ':');
			if (val != NULL) {
				val++;
				rootport = strtol(val, NULL, 10);
			}
			val = strchr(ptr, '/');
			if (val != NULL) {
				if (portp == NULL)
					portp = val;
				snprintf(ip, sizeof(ip), "%.*s",
				    (int)(portp - ptr),
				    ptr);
				addr = inet_addr(ip);
				DEBUG_PRINTF(1,("ip=%s addr=%#x\n",
					ip, addr));
				bcopy(val, rootpath, strlen(val) + 1);
			}
		} else {
			ptr--;
			bcopy(ptr, rootpath, strlen(ptr) + 1);
		}
	}
	if (addr == 0)
		addr = htonl(INADDR_NONE);
	return (addr);
}
