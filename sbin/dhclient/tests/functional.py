#
# Copyright (c) 2026 The FreeBSD Foundation
#
# This software was developed by Mark Johnston under sponsorship from
# the FreeBSD Foundation.
#
# SPDX-License-Identifier: BSD-2-Clause
#

import os
import select
import signal
import socket
import struct
import subprocess
import time

import pytest
from atf_python.sys.net.tools import ToolsHelper
from atf_python.sys.net.vnet import SingleVnetTestTemplate, VnetTestTemplate


def mac_to_chaddr(mac_str):
    """Convert a MAC address string to a 16-byte BOOTP chaddr."""
    mac_bytes = bytes.fromhex(mac_str.replace(":", ""))
    return mac_bytes + b"\x00" * (16 - len(mac_bytes))


def inet_cksum(data):
    """Compute the Internet checksum of a byte string."""
    data = bytes(data)
    if len(data) % 2 != 0:
        data += b"\x00"
    s = sum(struct.unpack("!{}H".format(len(data) // 2), data))
    while s > 0xffff:
        s = (s & 0xffff) + (s >> 16)
    return ~s & 0xffff


class TestDhclient(VnetTestTemplate):
    _SERVER_IP = "192.0.2.1"
    _CLIENT_IP = "192.0.2.10"

    TOPOLOGY = {
        "vnet1": {"ifaces": ["if1"]},
        "vnet2": {"ifaces": ["if1"]},
        "if1": {},
    }

    def vnet1_handler(self, vnet):
        """
        Run dhclient in vnet1 (the client side of the epair).  Send
        back the output of "ifconfig <iface>" once dhclient has finished
        its exchange.
        """
        ifname = vnet.iface_alias_map["if1"].name

        # Wait for the test body to be ready before starting dhclient.
        vnet.pipe.recv()

        try:
            result = subprocess.run(
                ["/sbin/dhclient", "-c", "/dev/null",
                 "-l", "dhclient.lease", ifname],
                capture_output=True, text=True, timeout=30,
            )
            stderr = result.stderr
        except subprocess.TimeoutExpired:
            stderr = "dhclient timed out"
        out = ToolsHelper.get_output("/sbin/ifconfig {}".format(ifname))
        lease = ""
        try:
            with open("dhclient.lease", "r") as f:
                lease = f.read()
        except FileNotFoundError:
            pass
        vnet.pipe.send({"ifconfig": out, "stderr": stderr, "lease": lease})

    def _setup_server(self):
        """Configure the server side of the epair and return its name."""
        ifname = self.vnet.iface_alias_map["if1"].name
        ToolsHelper.print_output(
            "/sbin/ifconfig {} inet {}/24 up".format(ifname, self._SERVER_IP)
        )
        # Import in the correct vnet, so as to not confuse Scapy
        import scapy.all as sp
        self.sp = sp
        return ifname

    def _do_dora(self, ifname, first_extra_opts=None, extra_opts=None,
                 sname=b"", file=b"", first_offer_hook=None):
        """
        Run a discover-offer-request-acknowledge exchange and
        return (discover_count, result).

        If first_extra_opts is set, it is used in the OFFER for the first
        DHCPDISCOVER only; subsequent DISCOVERs use extra_opts.

        If first_offer_hook is set, it is called with the OFFER for the
        first DHCPDISCOVER, and the packet it returns is sent instead.
        """
        discover_count = 0
        done = False

        def handle_dhcp(pkt):
            nonlocal discover_count, done

            msg_type = self.get_dhcp_type(pkt)
            if msg_type is None:
                return

            client_mac = pkt[self.sp.Ether].src
            xid = pkt[self.sp.BOOTP].xid

            if msg_type == "discover":
                discover_count += 1
                opts = extra_opts
                if discover_count == 1 and first_extra_opts is not None:
                    opts = first_extra_opts
                reply = self.build_reply(
                    ifname, self._SERVER_IP, self._CLIENT_IP, client_mac,
                    xid, "offer", extra_opts=opts, sname=sname, file=file,
                )
                if discover_count == 1 and first_offer_hook is not None:
                    reply = first_offer_hook(reply)
                self.sp.sendp(reply, iface=ifname, verbose=0)

            elif msg_type == "request":
                reply = self.build_reply(
                    ifname, self._SERVER_IP, self._CLIENT_IP, client_mac,
                    xid, "ack", sname=sname, file=file,
                )
                self.sp.sendp(reply, iface=ifname, verbose=0)
                done = True

        sniffer = self.sp.AsyncSniffer(
            iface=ifname,
            filter="udp and dst port 67",
            prn=handle_dhcp,
            stop_filter=lambda _: done,
            started_callback=lambda: self.send_object(
                self.vnet_map["vnet1"].pipe, "go",
            ),
        )
        sniffer.start()
        sniffer.join(timeout=30)

        assert done, "DHCP exchange did not complete"
        result = self.wait_object(self.vnet_map["vnet1"].pipe, timeout=15)
        return discover_count, result


    def get_dhcp_type(self, pkt):
        """Extract the DHCP message type from a packet."""
        if not pkt.haslayer(self.sp.DHCP):
            return None
        for opt in pkt[self.sp.DHCP].options:
            if isinstance(opt, tuple) and opt[0] == "message-type":
                return self.sp.DHCPTypes[opt[1]]
        return None

    def build_reply(self, iface, server_ip, client_ip, client_mac, xid, msg_type,
                    extra_opts=None, sname=b"", file=b""):
        """Build a DHCP OFFER or ACK packet."""
        options = [
            ("message-type", msg_type),
            ("server_id", server_ip),
            ("lease_time", 3600),
            ("subnet_mask", "255.255.255.0"),
            ("router", server_ip),
        ]
        if extra_opts:
            options.extend(extra_opts)
        options.append("end")

        return (
            self.sp.Ether(dst=client_mac, src=self.sp.get_if_hwaddr(iface))
            / self.sp.IP(src=server_ip, dst="255.255.255.255")
            / self.sp.UDP(sport=67, dport=68)
            / self.sp.BOOTP(op=2,
                xid=xid,
                yiaddr=client_ip,
                siaddr=server_ip,
                chaddr=mac_to_chaddr(client_mac),
                sname=sname,
                file=file,
            )
            / self.sp.DHCP(options=options)
        )

    @pytest.mark.require_user("root")
    @pytest.mark.require_progs(["scapy"])
    def test_classless_routes_truncated(self):
        """
        Verify that dhclient rejects a DHCPOFFER containing a truncated
        classless static routes option.

        A malformed option 121 payload is constructed with a valid first
        entry (default route, width=0) followed by a second entry with
        width=24 that has only 1 byte of subnet data instead of the
        required 3 bytes.

        The test sends the bad offer first, then a valid offer, and
        verifies that dhclient rejects the bad offer and successfully
        acquires a lease from the good one.
        """
        ifname = self._setup_server()
        bad_routes = (
            b"\x00"              # width=0 (default route)
            b"\xc0\xa8\x01\x01"  # gateway: 192.168.1.1
            b"\x18"              # width=24 (/24 subnet)
            b"\x0a"              # only 1 of 3 required subnet octets
        )
        discover_count, result = self._do_dora(
            ifname, first_extra_opts=[(121, bad_routes)],
        )
        assert discover_count >= 2, \
            "Expected dhclient to reject the first (bad) offer and retry"
        assert "inet {}".format(self._CLIENT_IP) in result["ifconfig"]

    @pytest.mark.require_user("root")
    @pytest.mark.require_progs(["scapy"])
    def test_filename_backslash(self):
        """
        Verify that backslashes in the BOOTP filename don't cause the
        lease to be rejected.  These can appear in Windows boot paths.
        """
        ifname = self._setup_server()
        discover_count, result = self._do_dora(
            ifname, file=b"\\windows\\boot\\pxeboot.com",
        )
        assert discover_count == 1, \
            "Lease with backslash in filename should be accepted"
        assert "inet {}".format(self._CLIENT_IP) in result["ifconfig"]

    @pytest.mark.require_user("root")
    @pytest.mark.require_progs(["scapy"])
    def test_sname_valid(self):
        """
        Verify that a valid server name is preserved in the lease file.
        """
        ifname = self._setup_server()
        discover_count, result = self._do_dora(
            ifname, sname=b"dhcp.example.com",
        )
        assert discover_count == 1
        assert "inet {}".format(self._CLIENT_IP) in result["ifconfig"]
        assert "dhcp.example.com" in result["lease"]

    @pytest.mark.require_user("root")
    @pytest.mark.require_progs(["scapy"])
    def test_sname_quote(self):
        """
        Verify that a double quote in the BOOTP server name causes the
        server name to be discarded but does not cause the lease to be
        rejected.  Values from the lease file may be handled by
        dhclient-script and thus are susceptible to shell injection.
        """
        ifname = self._setup_server()
        discover_count, result = self._do_dora(
            ifname, sname=b'evil"server',
        )
        assert discover_count == 1, \
            "Lease with quote in sname should be accepted"
        assert "inet {}".format(self._CLIENT_IP) in result["ifconfig"]
        assert 'evil"server' not in result["lease"], \
            "Server name with quote should not appear in the lease file"
        assert "server-name" not in result["lease"], \
            "Unsafe server name should be discarded entirely"

    def _offer_ip_hl_short(self, offer):
        """Encode an OFFER with an 8-byte IP header."""
        payload = bytes(offer[self.sp.BOOTP])
        ulen = 8 + len(payload)
        ip = bytearray(struct.pack("!BBHHH", 0x42, 0, 8 + ulen, 0, 0))
        struct.pack_into("!H", ip, 4, inet_cksum(ip))
        udp = struct.pack("!HHHH", (64 << 8) | socket.IPPROTO_UDP, 68,
                          ulen, 0)
        return self.sp.Raw(load=bytes(offer)[:14] + ip + udp + payload)

    def _offer_udp_hdr_truncated(self, offer):
        """
        Build a frame which ends immediately after the UDP destination
        port, the last field examined by dhclient's BPF filter.
        """
        ip = bytearray(struct.pack(
            "!BBHHHBBH4s4s", 0x4f, 0, 60 + 4, 0, 0, 64, socket.IPPROTO_UDP,
            0, socket.inet_aton(self._SERVER_IP),
            socket.inet_aton("255.255.255.255"),
        ))
        ip += b"\x01" * 40
        struct.pack_into("!H", ip, 10, inet_cksum(ip))
        udp = struct.pack("!HH", 67, 68)
        return self.sp.Raw(load=bytes(offer)[:14] + ip + udp)

    def _offer_udp_len_short(self, offer, ulen, chksum):
        """Set the UDP length and checksum fields of an OFFER."""
        bad = offer.copy()
        bad[self.sp.UDP].len = ulen
        bad[self.sp.UDP].chksum = chksum
        return bad

    @pytest.mark.parametrize("kind", [
        "ip_hl_short",
        "udp_hdr_truncated",
        "udp_len_short_cksum",
        "udp_len_short_nocksum",
    ])
    @pytest.mark.require_user("root")
    @pytest.mark.require_progs(["scapy"])
    def test_malformed_udp_ip_hdr(self, kind):
        """
        Verify that dhclient discards packets with invalid IP header or
        UDP lengths.  A bogus packet is sent in place of the first
        DHCPOFFER.
        """
        ifname = self._setup_server()
        hooks = {
            "ip_hl_short": self._offer_ip_hl_short,
            "udp_hdr_truncated": self._offer_udp_hdr_truncated,
            "udp_len_short_cksum":
                lambda offer: self._offer_udp_len_short(offer, 7, 0xffff),
            "udp_len_short_nocksum":
                lambda offer: self._offer_udp_len_short(offer, 0, 0),
        }
        discover_count, result = self._do_dora(
            ifname, first_offer_hook=hooks[kind],
        )
        assert discover_count >= 2, \
            "Expected dhclient to discard the bogus offer and retry"
        assert "inet {}".format(self._CLIENT_IP) in result["ifconfig"]


class DhclientTapBase(SingleVnetTestTemplate):
    """
    Run dhclient on a tap(4) interface in link0 mode, so that the link
    can be flapped by closing and opening the device without losing the
    address.  dhclient starts with a recorded lease and no DHCP server,
    or with no lease and a test that answers it on the device.
    """
    IFTYPE = "tap"
    _CLIENT_IP = "192.0.2.10"
    _SERVER_IP = "192.0.2.1"
    _SERVER_MAC = "02:00:00:00:00:01"

    def _open_tap(self):
        self.tapfd = os.open("/dev/{}".format(self.ifname), os.O_RDWR)

    def _close_tap(self):
        os.close(self.tapfd)
        self.tapfd = None

    def _flap_link(self):
        self._close_tap()
        time.sleep(1)
        self._open_tap()

    def _setup_client(self, expiry, timeout=8):
        """
        Write a dhclient.conf with short timeouts, a script that logs
        each reason before running dhclient-script, and a lease file
        whose lease expires at the given time, or an empty one if it is
        None.
        """
        self.ifname = self.vnet.iface_alias_map["if1"].name
        self.dhclient = None
        self.tapfd = None
        ToolsHelper.print_output(
            "/sbin/ifconfig {} link0 up".format(self.ifname))
        self._open_tap()

        cwd = os.getcwd()
        self.conf = os.path.join(cwd, "dhclient.conf")
        self.lease = os.path.join(cwd, "dhclient.lease")
        self.log = os.path.join(cwd, "dhclient.log")
        self.script_log = os.path.join(cwd, "script.log")
        script = os.path.join(cwd, "script.sh")
        with open(script, "w") as f:
            f.write("#!/bin/sh\n"
                    "echo \"$reason\" >> {}\n"
                    "exec /sbin/dhclient-script \"$@\"\n"
                    .format(self.script_log))
        os.chmod(script, 0o755)
        with open(self.conf, "w") as f:
            f.write("script \"{}\";\n"
                    "initial-interval 1;\n"
                    "backoff-cutoff 2;\n"
                    "reboot 1;\n"
                    "timeout {};\n".format(script, timeout))
        with open(self.lease, "w") as f:
            if expiry is None:
                return
            date = time.strftime("%w %Y/%m/%d %H:%M:%S",
                                 time.gmtime(expiry))
            f.write("lease {{\n"
                    "  interface \"{}\";\n"
                    "  fixed-address {};\n"
                    "  option subnet-mask 255.255.255.0;\n"
                    "  renew {};\n"
                    "  rebind {};\n"
                    "  expire {};\n"
                    "}}\n".format(self.ifname, self._CLIENT_IP,
                                  date, date, date))

    def _start_dhclient(self):
        with open(self.log, "w") as log:
            self.dhclient = subprocess.Popen(
                ["/sbin/dhclient", "-d", "-c", self.conf, "-l", self.lease,
                 "-p", os.path.join(os.getcwd(), "dhclient.pid"),
                 self.ifname],
                stdout=log, stderr=subprocess.STDOUT,
            )

    def _dhcp_reply(self, xid, chaddr, msg_type, lease, renewal):
        """Build a DHCP reply from the server for dhclient."""
        import scapy.all as sp

        return bytes(
            sp.Ether(src=self._SERVER_MAC, dst="ff:ff:ff:ff:ff:ff")
            / sp.IP(src=self._SERVER_IP, dst="255.255.255.255")
            / sp.UDP(sport=67, dport=68)
            / sp.BOOTP(op=2, xid=xid, yiaddr=self._CLIENT_IP,
                       siaddr=self._SERVER_IP, chaddr=chaddr)
            / sp.DHCP(options=[
                ("message-type", msg_type),
                ("server_id", self._SERVER_IP),
                ("lease_time", lease),
                ("renewal_time", renewal),
                ("subnet_mask", "255.255.255.0"),
                "end",
            ])
        )

    def _serve_lease(self, renewal, lease=60):
        """
        Answer the DHCPDISCOVER and the DHCPREQUEST of dhclient on the
        device with a lease whose renewal is due in the given time.
        """
        import scapy.all as sp

        replies = {1: "offer", 3: "ack"}
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            if not select.select([self.tapfd], [], [], 0.5)[0]:
                continue
            pkt = sp.Ether(os.read(self.tapfd, 2048))
            if not pkt.haslayer(sp.DHCP):
                continue
            opts = dict(o for o in pkt[sp.DHCP].options
                        if isinstance(o, tuple))
            msg_type = replies.get(opts.get("message-type"))
            if msg_type is None:
                continue
            os.write(self.tapfd, self._dhcp_reply(
                pkt[sp.BOOTP].xid, pkt[sp.BOOTP].chaddr, msg_type, lease,
                renewal))
            if msg_type == "ack":
                return
        pytest.fail("No DHCPREQUEST from dhclient")

    def _wait_log(self, cond, timeout):
        """Wait until cond() is true for the dhclient output."""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            with open(self.log, "r") as f:
                if cond(f.read()):
                    return
            time.sleep(0.2)
        with open(self.log, "r") as f:
            pytest.fail("dhclient output:\n" + f.read())

    def _cleanup_client(self):
        if self.dhclient is not None:
            self.dhclient.send_signal(signal.SIGCONT)
            self.dhclient.terminate()
            self.dhclient.wait(timeout=10)
        if self.tapfd is not None:
            self._close_tap()

    def _script_reasons(self):
        with open(self.script_log, "r") as f:
            return f.read().split()


class TestDhclientTap(DhclientTapBase):
    """dhclient tests on a tap(4) interface."""

    @pytest.mark.require_user("root")
    def test_expired_address_removed(self):
        """
        Verify that the address of a lease that expires while no server
        answers DHCPDISCOVER is removed when dhclient gives up.
        """
        # Expire the lease after INIT-REBOOT, but before the panic.
        self._setup_client(int(time.time()) + 6)
        addr = "inet {}".format(self._CLIENT_IP)
        ToolsHelper.print_output("/sbin/ifconfig {} inet {}/24".format(
            self.ifname, self._CLIENT_IP))
        try:
            self._start_dhclient()
            self._wait_log(lambda out: "No working leases" in out, 30)
            out = ToolsHelper.get_output(
                "/sbin/ifconfig {}".format(self.ifname))
        finally:
            self._cleanup_client()
        assert addr not in out, "The expired address was not removed"
        assert "EXPIRE" in self._script_reasons()

    @pytest.mark.require_user("root")
    def test_expire_runs_once(self):
        """
        Verify that a link flap after the lease expired does not make
        dhclient run the EXPIRE script for it a second time.
        """
        self._setup_client(int(time.time()) - 60)
        try:
            self._start_dhclient()
            self._wait_log(lambda out: "DHCPDISCOVER" in out, 10)
            self._flap_link()
            self._wait_log(
                lambda out: "DHCPDISCOVER" in out.partition("down -> up")[2],
                10)
        finally:
            self._cleanup_client()
        assert self._script_reasons().count("EXPIRE") == 1, \
            "EXPIRE ran more than once for the same lease"

    @pytest.mark.require_user("root")
    def test_link_flap_while_stopped(self):
        """
        Verify that dhclient notices a link flap that is over by the time
        it reads the routing messages, as after a resume: an INIT-REBOOT
        follows.
        """
        self._setup_client(int(time.time()) - 60)
        try:
            self._start_dhclient()
            self._wait_log(lambda out: "DHCPDISCOVER" in out, 10)
            # The process from Popen() is the one that reads the routing
            # socket, the privileged one is its child.
            self.dhclient.send_signal(signal.SIGSTOP)
            self._close_tap()
            time.sleep(0.5)
            self._open_tap()
            time.sleep(0.5)
            self.dhclient.send_signal(signal.SIGCONT)
            self._wait_log(
                lambda out: "DHCPDISCOVER" in out.partition("down -> up")[2],
                10)
        finally:
            self._cleanup_client()


class TestDhclientClock(DhclientTapBase):
    """
    dhclient tests that step the wall clock.  The vnet jail is allowed to
    set it, which sets it for the whole system: the tests are exclusive.
    """
    TOPOLOGY = {
        "vnet1": {"ifaces": ["if1"], "opts": ["allow.settime"]},
        "if1": {"type": "tap", "prefixes4": [], "prefixes6": []},
    }

    def setup_method(self, method):
        if subprocess.run(
                ["/sbin/sysctl", "-n", "security.jail.param.allow.settime"],
                capture_output=True).returncode != 0:
            pytest.skip("Jails cannot be allowed to set the clock")
        super().setup_method(method)

    def _offset_file(self):
        return os.path.join(os.getcwd(), "clock_offset")

    def _step_clock(self, seconds):
        """
        Step the wall clock forward.  Its offset from the monotonic clock
        is saved first, so that the cleanup can put it back if the test
        does not.
        """
        offset = (time.clock_gettime(time.CLOCK_REALTIME) -
                  time.clock_gettime(time.CLOCK_MONOTONIC))
        with open(self._offset_file(), "w") as f:
            f.write(repr(offset))
        time.clock_settime(time.CLOCK_REALTIME,
                           time.clock_gettime(time.CLOCK_REALTIME) + seconds)

    def _restore_clock(self):
        try:
            with open(self._offset_file(), "r") as f:
                offset = float(f.read())
        except FileNotFoundError:
            return
        time.clock_settime(time.CLOCK_REALTIME,
                           time.clock_gettime(time.CLOCK_MONOTONIC) + offset)
        os.unlink(self._offset_file())

    def cleanup_test_clock_jump(self, test_id):
        self._restore_clock()
        self.cleanup(test_id)

    @pytest.mark.is_exclusive(True)
    @pytest.mark.require_user("root")
    @pytest.mark.require_progs(["scapy"])
    def test_clock_jump(self):
        """
        Verify that dhclient renews the lease right away when the wall
        clock steps past the renewal time, as it does over a suspend.
        """
        self._setup_client(None)
        request = "DHCPREQUEST on {} to {}".format(self.ifname,
                                                   self._SERVER_IP)
        try:
            self._start_dhclient()
            self._serve_lease(60, lease=120)
            self._wait_log(lambda out: "bound to" in out, 10)
            try:
                self._step_clock(70)
                # dhclient reads the clock when poll(2) returns: wake it
                # up with a reply that it drops.
                os.write(self.tapfd,
                         self._dhcp_reply(0, b"", "ack", 120, 60))
                self._wait_log(
                    lambda out: request in out.partition("Clock jumped")[2],
                    10)
            finally:
                self._restore_clock()
        finally:
            self._cleanup_client()
