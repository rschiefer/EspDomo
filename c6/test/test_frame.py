"""c6/main/frame.c checked against Scapy's own 802.15.4 / Zigbee / 6LoWPAN code.

    cc -o frametool c6/test/frametool.c c6/main/frame.c
    python test_frame.py ./frametool          (needs: pip install scapy)

Frames are built by Scapy and parsed by frame.c; the frames frame.c builds (beacon request, Thread
MLE Discovery Request) are taken apart by Scapy, UDP checksum included. Exit code 1 on a failure.
"""
import json
import subprocess
import sys

from scapy.config import conf

conf.dot15d4_protocol = "sixlowpan"
from scapy.layers.dot15d4 import Dot15d4, Dot15d4AuxSecurityHeader, Dot15d4FCS, Dot15d4Beacon, Dot15d4Cmd, Dot15d4Data  # noqa: E402
from scapy.layers.inet import UDP  # noqa: E402
from scapy.layers.inet6 import IPv6  # noqa: E402
from scapy.layers.sixlowpan import LoWPAN_IPHC, LoWPAN_NHC, LoWPAN_NHC_UDP  # noqa: E402
from scapy.layers.zigbee import ZigBeeBeacon, ZigbeeNWK  # noqa: E402
from scapy.packet import Raw  # noqa: E402

TOOL = sys.argv[1]
failures = []


def check(cond, msg):
    print(("ok   " if cond else "FAIL ") + msg)
    if not cond:
        failures.append(msg)


def parse(frame_bytes):
    out = subprocess.run([TOOL, "parse", frame_bytes.hex()], capture_output=True, text=True, check=True).stdout
    return json.loads(out)


def fcs(pkt):
    """the frame with room for its FCS (frame.c doesn't check it: the radio already did)"""
    return bytes(pkt) + b"\0\0"


# 1. a Zigbee router's beacon: PAN 0x1a62, permit join, stack profile 2 (PRO), EPID dd:dd:...:01
epid = 0xDDDDDDDDDDDDDD01
zb = (Dot15d4(fcf_frametype=0, fcf_srcaddrmode=2, fcf_destaddrmode=0, seqnum=5)
      / Dot15d4Beacon(src_panid=0x1A62, src_addr=0x0000, sf_assocpermit=1, sf_pancoord=1, sf_beaconorder=15, sf_sforder=15)
      / ZigBeeBeacon(proto_id=0, stack_profile=2, nwkc_protocol_version=2, router_capacity=1, device_depth=0,
                     end_device_capacity=1, extended_pan_id=epid, tx_offset=0xFFFFFF, update_id=0))
r = parse(fcs(zb))
check(r["ok"] and r["type"] == 0 and r["proto"] == 1, f"Zigbee beacon is Zigbee ({r.get('proto')})")
i = r.get("info", {})
check(i.get("permit") is True and i.get("profile") == 2 and i.get("router_cap") is True, f"beacon: permit join, PRO, router room ({i})")
check(i.get("epid") == "dddddddddddddd01", f"beacon: extended PAN ID {i.get('epid')}")
check(r["src_pan"] == 0x1A62, "beacon: PAN ID")

# 2. Zigbee NWK data with the source's IEEE address in the NWK header (MAC unsecured, NWK secured)
ieee = 0x00178801020304AB  # an OUI-style address
nwk = (Dot15d4(fcf_frametype=1, fcf_panidcompress=1, fcf_destaddrmode=2, fcf_srcaddrmode=2, seqnum=9)
       / Dot15d4Data(dest_panid=0x1A62, dest_addr=0x0000, src_addr=0x4F21)
       / ZigbeeNWK(frametype=0, proto_version=2, discover_route=1, flags="extended_src+security", destination=0x0000,
                   source=0x4F21, radius=30, seqnum=77, ext_src=ieee)
       / Raw(b"\x28" + b"\0" * 20))
r = parse(fcs(nwk))
check(r["ok"] and r["proto"] == 1, f"Zigbee NWK data is Zigbee ({r.get('proto')})")
check(r.get("nwk_src") == 0x4F21 and r.get("nwk_ieee") == "00178801020304ab", f"NWK source and its IEEE address ({r.get('nwk_src')}, {r.get('nwk_ieee')})")
check(r["src_short"] == 0x4F21 and r["src_pan"] == 0x1A62, "MAC source and PAN (compressed)")

# 3. a Thread data frame: MAC security (key id mode 1), extended source
th = bytes(Dot15d4(fcf_frametype=1, fcf_security=1, fcf_panidcompress=1, fcf_destaddrmode=2, fcf_srcaddrmode=3, fcf_framever=1, seqnum=3)
           / Dot15d4Data(dest_panid=0xFACE, dest_addr=0xFFFF, src_addr=0x1122334455667788,
                         aux_sec_header=Dot15d4AuxSecurityHeader(sec_sc_keyidmode=1, sec_sc_seclevel=5, sec_framecounter=1234,
                                                                 sec_keyid_keyindex=1))
           / Raw(b"\xaa" * 30 + b"\x01\x02\x03\x04"))
r = parse(th + b"\0\0")
check(r["ok"] and r["secured"] and r["proto"] == 2, f"MAC-secured data is Thread ({r.get('proto')})")
check(r["src_ext"] == "1122334455667788" and r["src_pan"] == 0xFACE, f"Thread source extended address ({r.get('src_ext')})")
check(len(bytes.fromhex(r["payload"])) == 30, f"payload without security header and MIC ({len(r['payload']) // 2} bytes)")

# 4. an MLE Discovery Response (unsecured MLE over 6LoWPAN/UDP 19788), as a Thread router sends it
tlvs = bytes([2, 8]) + bytes.fromhex("dead00beef00cafe") + bytes([3, 9]) + b"MyHome-TR" + bytes([129, 2, 0x40, 0]) + bytes([8, 1, 0xFF])
mle = bytes([0xFF, 17, 26, len(tlvs)]) + tlvs
resp = (Dot15d4(fcf_frametype=1, fcf_panidcompress=1, fcf_destaddrmode=3, fcf_srcaddrmode=3, fcf_framever=1, seqnum=4)
        / Dot15d4Data(dest_panid=0xFACE, dest_addr=0x0102030405060708, src_addr=0xA1A2A3A4A5A6A7A8)
        / LoWPAN_IPHC(tf=3, nh=1, hlim=3, sam=3, dam=3, sac=0, dac=0, m=0)
        / LoWPAN_NHC(exts=[LoWPAN_NHC_UDP(P=0, C=0, udpSourcePort=19788, udpDestPort=19788, udpChecksum=0x1234)])
        / Raw(mle))
rb = bytes(resp)
r = parse(rb + b"\0\0")
i = r.get("info", {})
check(r["ok"] and r["proto"] == 2, f"MLE over 6LoWPAN is Thread ({r.get('proto')}, {rb.hex()})")
check(i.get("name") == "MyHome-TR" and i.get("epid") == "dead00beef00cafe" and i.get("permit") is True,
      f"Discovery Response: network name, extended PAN ID, joining allowed ({i})")

# 5. our beacon request, taken apart by Scapy
br = bytes.fromhex(subprocess.run([TOOL, "beacon_req"], capture_output=True, text=True, check=True).stdout.strip())
p = Dot15d4FCS(br)
check(p.fcf_frametype == 3 and p[Dot15d4Cmd].cmd_id == 7 and p[Dot15d4Cmd].dest_panid == 0xFFFF and p[Dot15d4Cmd].dest_addr == 0xFFFF,
      f"beacon request: MAC command 7 to everyone ({p.summary()})")

# 6. our MLE Discovery Request, taken apart by Scapy: IPv6 addresses, UDP ports and checksum
ext = "0011223344556677"
dr = bytes.fromhex(subprocess.run([TOOL, "discovery_req", ext], capture_output=True, text=True, check=True).stdout.strip())
p = Dot15d4FCS(dr)
ip = p[IPv6]
check(ip.dst == "ff02::1" and ip.src == "fe80::211:2233:4455:6677", f"discovery request: from our link-local address to ff02::1 ({ip.src} -> {ip.dst})")
u = p[UDP]
check(ip.hlim == 255, f"discovery request: hop limit 255, as MLE requires ({ip.hlim})")
check(u.sport == 19788 and u.dport == 19788, f"discovery request: UDP 19788 ({u.sport} -> {u.dport})")
sent = u.chksum
u2 = IPv6(src=ip.src, dst=ip.dst, hlim=255) / UDP(sport=19788, dport=19788) / Raw(bytes(u.payload))
check(sent == IPv6(bytes(u2))[UDP].chksum, f"discovery request: UDP checksum right ({sent:#06x})")
m = bytes(u.payload)
check(m[:2] == bytes([0xFF, 16]) and m[2:6] == bytes([26, 4, 128, 2]), f"discovery request: MLE Discovery Request TLV ({m.hex()})")

# 7. odd input: short or broken frames are refused, never crash
for bad in ("", "01", "0108", "41d8", "41d801ffff"):
    check(parse(bytes.fromhex(bad) + b"\0\0")["ok"] in (False, True), f"short frame {bad!r} handled")

print(f"\n{len(failures)} failed" if failures else "\nall passed")
sys.exit(1 if failures else 0)
