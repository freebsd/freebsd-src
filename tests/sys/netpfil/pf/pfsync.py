#
# SPDX-License-Identifier: BSD-2-Clause
#
# Copyright (c) 2026 Rubicon Communications, LLC (Netgate)
#
# Redistribution and use in source and binary forms, with or without
# modification, are permitted provided that the following conditions
# are met:
# 1. Redistributions of source code must retain the above copyright
#    notice, this list of conditions and the following disclaimer.
# 2. Redistributions in binary form must reproduce the above copyright
#    notice, this list of conditions and the following disclaimer in the
#    documentation and/or other materials provided with the distribution.
#
# THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
# ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
# IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
# ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
# FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
# DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
# OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
# HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
# LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
# OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
# SUCH DAMAGE.

import pytest
import selectors
import socket
import sys
from utils import DelayedSend
from atf_python.sys.net.tools import ToolsHelper
from atf_python.sys.net.vnet import VnetTestTemplate

from scapy.layers.inet import (
    IP
)
from scapy.packet import (
    Packet,
    bind_layers,
)
from scapy.fields import (
        ByteField,
        Field,
        IP6Field,
        IntField,
        FieldLenField,
        LongField,
        NBytesField,
        PacketField,
        PacketListField,
        ShortField,
        SignedIntField,
        StrFixedLenField,
        XIntField,
        XLongField,
        XNBytesField,
    )

class PFSync_State_Key(Packet):
    name = "state key"
    fields_desc = [IP6Field("src", "::"),
                   IP6Field("dst", "::"),
                   ShortField("src_port", 0),
                   ShortField("dst_port", 0)]

    def extract_padding(self, p):
        return "", p

class PFSync_State_Scrub(Packet):
    name = "scrub"
    fields_desc = [ShortField("flags", 0),
                   ByteField("ttl", 0),
                   ByteField("flag", 0),
                   IntField("ts_mod", 0)]

    def extract_padding(self, p):
        return "", p

class PFSync_State_Peer(Packet):
    name = "state peer"
    fields_desc = [PacketField("scrub", PFSync_State_Scrub(), PFSync_State_Scrub),
                   IntField("seqlo", 0),
                   IntField("seqhi", 0),
                   IntField("seqdiff", 0),
                   ShortField("max_win", 0),
                   ShortField("mss", 0),
                   ByteField("state", 0),
                   ByteField("wscale", 0),
                   NBytesField("pad", 0, 6)]

    def extract_padding(self, p):
        return "", p

class _PFSync_SubHeader(Packet):
    name = "pfsync_subheader"
    fields_desc = [ByteField("action", 0),
                  ByteField("_pad0", 0),
                  ShortField("count", 1)]

class PFSync_Payload(Packet):
    name = "pfsync_subheader"
    fields_desc = [_PFSync_SubHeader]

    registered_payloads = {}

    def extract_padding(self, p):
        return b"", p

    @classmethod
    def register_variant(cls):
        cls.registered_payloads[cls.action.default] = cls

    @classmethod
    def dispatch_hook(cls, pkt=None, *args, **kargs):
        if pkt:
            action = pkt[0]
            if action in  cls.registered_payloads:
                return cls.registered_payloads[action]
        return cls

class PFSync_Clear(PFSync_Payload):
    name = "pfsync_clr"
    action = 0
    fields_desc = [_PFSync_SubHeader,
                 StrFixedLenField("ifname", "", length=16),
                 XIntField("creatorid", 0)]

class PFSync_Insert(PFSync_Payload):
    name = "pfsync_ins"
    action = 1
    fields_desc = [_PFSync_SubHeader]
    # TODO

class PFSync_IACK(PFSync_Payload):
    name = "pfsync_iack"
    action = 2
    fields_desc = [_PFSync_SubHeader,
                  XLongField("id", 0),
                  XIntField("creatorid", 0)]

class PFSync_Update(PFSync_Payload):
    name = "pfsync_upd"
    action = 3
    fields_desc = [_PFSync_SubHeader]
    # TODO

class PFSync_Update_C(PFSync_Payload):
    name = "pfsync_upd_c"
    action = 4
    fields_desc = [_PFSync_SubHeader]
    # TODO

class PFSync_UpdateRequest(PFSync_Payload):
    name = "pfsync_upd_req"
    action = 5
    fields_desc = [_PFSync_SubHeader,
                  XLongField("id", 0),
                  XIntField("creatorid", 0)]

class PFSync_Error(PFSync_Payload):
    name = "pfsync_error"
    action = 6
    fields_desc = [_PFSync_SubHeader]

class PFSync_Delete_C(PFSync_Payload):
    name = "pfsync_del_c"
    action = 7
    fields_desc = [_PFSync_SubHeader,
                  XLongField("id", 0),
                  XIntField("creatorid", 0)]

class PFSync_Error_2(PFSync_Error):
    action = 8

class PFSync_Error_3(PFSync_Error):
    action = 9

class PFSync_Bus(PFSync_Payload):
    name = "pfsync_bus"
    action = 10
    fields_desc = [_PFSync_SubHeader,
                  XIntField("creatorid", 0),
                  IntField("endtime", 0),
                  ByteField("status", 0),
                  NBytesField("_pad", 0, 3)]

class PFSync_TDB(PFSync_Payload):
    name = "pfsync_tdb"
    action = 11
    fields_desc = [_PFSync_SubHeader,
                   IntField("spi", 0),
                   NBytesField("dst", 0, 20),
                   IntField("rpl", 0),
                   LongField("cur_bytes", 0),
                   ByteField("sproto", 0),
                   ByteField("updates", 0),
                   ShortField("_pad", 0)]

class PFSync_EOF(PFSync_Payload):
    name = "pfsync_eof"
    action = 12
    fields_desc = [_PFSync_SubHeader]

class PFSync_Insert_1400(PFSync_Payload):
    name = "pfsync_ins_1400"
    action = 13
    fields_desc = [_PFSync_SubHeader]
    # TODO

class PFSync_Update_1400(PFSync_Payload):
    name = "pfsync_upd_1400"
    action = 14
    fields_desc = [_PFSync_SubHeader]
    # TODO

class _PFSync_State_1500(Packet):
    name = "pfsync state 1500"
    fields_desc = [XLongField("id", 0),
                  StrFixedLenField("ifname", "", length=16),
                  PacketField("wire_key", PFSync_State_Key(), PFSync_State_Key),
                  PacketField("stack_key", PFSync_State_Key(), PFSync_State_Key),
                  PacketField("src", PFSync_State_Peer(), PFSync_State_Peer),
                  PacketField("dst", PFSync_State_Peer(), PFSync_State_Peer),
                  IP6Field("rt_addr", "::"),
                  IntField("rule", 0),
                  IntField("anchor", 0),
                  IntField("nat_rule", 0),
                  IntField("creation", 0),
                  IntField("expire", 0),
                  XNBytesField("packets", 0, 2 * 2 * 4),
                  XNBytesField("bytes", 0, 2 * 2 * 4),
                  XIntField("creatorid", 0),
                  StrFixedLenField("tagname", "", length=64),
                  StrFixedLenField("rt_ifname", "", length=16),
                  StrFixedLenField("orig_ifname", "", length=16),
                  SignedIntField("rtableid", 0),
                  ShortField("state_flags", 0),
                  ShortField("qid", 0),
                  ShortField("pqid", 0),
                  ShortField("dnpipe", 0),
                  ShortField("dnrpipe", 0),
                  ShortField("max_mss", 0),
                  ByteField("wire_af", 0),
                  ByteField("stack_af", 0),
                  ByteField("rt_af", 0),
                  ByteField("wire_proto", 0),
                  ByteField("stack_proto", 0),
                  ByteField("log", 0),
                  ByteField("timeout", 0),
                  ByteField("direction", 0),
                  ByteField("rt", 0),
                  ByteField("min_ttl", 0),
                  ByteField("set_to", 0),
                  NBytesField("set_prio", 0, 2),
                  NBytesField("spare", 0, 3)]

class PFSync_Insert_1500(PFSync_Payload):
    name = "pfsync_ins_1500"
    action = 15
    fields_desc = [_PFSync_SubHeader,
                   _PFSync_State_1500]

class PFSync_Update_1500(PFSync_Payload):
    name = "pfsync_upd_1500"
    action = 16
    fields_desc = [_PFSync_SubHeader,
                   _PFSync_State_1500]

class PFSync(Packet):
    """
        PFSync header
    """
    name = "pfsync"
    fields_desc = [ByteField("version", 5),
                  ByteField("_pad", 0),
                  FieldLenField("len", None,
                                length_of="elements",
                                adjust=lambda pkt, x:x + 20),
                  XNBytesField("pfcksum", 0, 16),
                  PacketListField("elements", [], PFSync_Payload, length_from=lambda x: x.len - 20)]

bind_layers(IP, PFSync, proto=240)

class TestPFsync(VnetTestTemplate):
    REQUIRED_MODULES = [ "pfsync" ]
    TOPOLOGY = {
        "vnet1": {"ifaces": ["if1"]},
        "vnet2": {"ifaces": ["if1"]},
        "if1": {"prefixes4": [("192.0.2.1/24", "192.0.2.2/24")]},
    }

    def vnet2_handler(self, vnet):
        ifname = vnet.iface_alias_map["if1"].name

        ToolsHelper.print_output("/sbin/pfctl -e")
        ToolsHelper.pf_rules([
            "pass",
        ])
        ToolsHelper.print_output("/sbin/ifconfig pfsync0 syncdev %s maxupd 1 up" % ifname)

    def test_short_bus(self):
        ifname = self.vnet.iface_alias_map["if1"].name
        src_mac = self.vnet.iface_alias_map["if1"].ether
        dst_mac = self.vnet.iface_alias_map["if1"].epairb.ether

        import scapy.all as sp

        # Send a short bulk status update, with count=0
        pkt = sp.Ether(src=src_mac, dst=dst_mac) \
            / sp.IP(src="192.0.2.1", dst="192.0.2.2", ttl=255) \
            / PFSync(elements=[
                _PFSync_SubHeader(action=10, count=0),
                 ])
        s = DelayedSend(pkt, sendif=ifname)

        # The above would panic the kernel. It will now be rejected, and we'll
        # receive some pfsync traffic
        packets = sp.sniff(iface=ifname, timeout=5)
        for r in packets:
            r.show()

    def test_in_upd(self):
        """
            Test validation of AF in upd messages
        """
        ifname = self.vnet.iface_alias_map["if1"].name
        dst_ifname = self.vnet.iface_alias_map["if1"].epairb.name
        src_mac = self.vnet.iface_alias_map["if1"].ether
        dst_mac = self.vnet.iface_alias_map["if1"].epairb.ether

        import scapy.all as sp

        # Create a state with an invalid AF (via update) and then delete it
        pkt = sp.Ether(src=src_mac, dst=dst_mac) \
            / sp.IP(src="192.0.2.1", dst="192.0.2.2", ttl=255) \
            / PFSync(elements=[
                  PFSync_Update_1500(
                      id=42,
                      creatorid=144,
                      ifname=dst_ifname,
                      orig_ifname=dst_ifname,
                      rt_ifname=dst_ifname,
                      rule=0xffffffff,
                      anchor=0xffffffff,
                      nat_rule=0xffffffff,
                      rtableid=-1,
                      wire_key=PFSync_State_Key(src="2001:db8::1", src_port=22, dst="2001:db8::2", dst_port=22),
                      stack_key=PFSync_State_Key(src="2001:db8::1", src_port=22, dst="2001:db8::2", dst_port=22),
                      src=PFSync_State_Peer(state=12), #PF_TCPS_PROXY_DST
                      dst=PFSync_State_Peer(state=1),
                      wire_af=3,
                      stack_af=28,
                      wire_proto=6,  # TCP
                      stack_proto=6, # TCP
                      direction=1, # PF_IN
                      timeout= 2, # PFTM_TCP_ESTABLISHED
                      creation=100,
                      expire=1000,
                  ),
                  PFSync_Delete_C(
                      id=42,
                      creatorid=144,
                  ),
                  PFSync_EOF()
                 ])
        s = DelayedSend(pkt, sendif=ifname)

        # The above would panic the kernel. It will now be rejected, and we'll
        # receive some pfsync traffic
        packets = sp.sniff(iface=ifname, timeout=5)
        for r in packets:
            r.show()
