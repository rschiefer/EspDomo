"""The QR scanner (/qr.js = main/web/vendor/jsQR.js + main/web/qrscan.js) read in V8.

    python run_qr.py ../../main/web     (needs: pip install mini-racer qrcode)

Makes Z-Wave QR codes (a made-up DSK, valid checksum), draws them as camera-like pictures (small
in the frame, turned, grey on grey, mirrored light-on-dark) and checks that the bundled decoder
reads them and that espQr.zwave() gets the PIN and DSK out. Exit code 1 on any failed check.
"""
import hashlib
import math
import os
import sys

import qrcode
from py_mini_racer import MiniRacer


def zwave_text(version, dsk_digits, tail=""):
    """A Z-Wave QR code's text: 90, version, checksum (SHA-1 of the rest), keys, DSK, TLVs"""
    rest = "135" + dsk_digits + tail  # requested keys: S2 unauth + auth + access (as on many labels)
    h = hashlib.sha1(rest.encode()).digest()
    return "90" + version + "%05d" % (h[0] << 8 | h[1]) + rest


def picture(text, size=480, scale=4, angle=0.0, ink=0, paper=255, invert=False, at=(0.5, 0.5)):
    """RGBA pixels of a camera-like frame with the code somewhere in it"""
    q = qrcode.QRCode(border=4, error_correction=qrcode.constants.ERROR_CORRECT_L)
    q.add_data(text)
    q.make(fit=True)
    m = q.get_matrix()
    n = len(m)
    cx, cy = size * at[0], size * at[1]
    c, s = math.cos(-angle), math.sin(-angle)
    out = bytearray(size * size * 4)
    bg = 128
    for y in range(size):
        for x in range(size):
            dx, dy = x - cx, y - cy
            u = (dx * c - dy * s) / scale + n / 2
            v = (dx * s + dy * c) / scale + n / 2
            if 0 <= u < n and 0 <= v < n:
                dark = m[int(v)][int(u)]
                if invert:
                    dark = not dark
                g = ink if dark else paper
            else:
                g = bg
            o = (y * size + x) * 4
            out[o:o + 4] = bytes((g, g, g, 255))
    return out, size


def main():
    web = sys.argv[1]
    js = open(os.path.join(web, "vendor", "jsQR.js")).read() + "\n" + open(os.path.join(web, "qrscan.js")).read()
    ctx = MiniRacer()
    ctx.eval("var window = globalThis, self = globalThis;")
    ctx.eval(js)
    failures = []

    def check(cond, msg):
        print(("ok   " if cond else "FAIL ") + msg)
        if not cond:
            failures.append(msg)

    def read(pix, size):
        ctx.eval("var __px = new Uint8ClampedArray(%d);" % len(pix))
        # hand the pixels over in chunks (one big literal is slow to parse)
        step = 1 << 16
        for i in range(0, len(pix), step):
            chunk = ",".join(str(b) for b in pix[i:i + step])
            ctx.eval("__px.set([%s], %d);" % (chunk, i))
        return ctx.eval("espQr.decodeRGBA(__px, %d, %d, true)" % (size, size))

    dsk = "".join("%05d" % ((i * 7919 + 12345) % 65536) for i in range(8))
    ss = zwave_text("01", dsk, "0010" + "00" + "0"*6)  # SmartStart, a product-type TLV-ish tail
    s2 = zwave_text("00", dsk)

    check(read(*picture(ss)) == ss, "a SmartStart code, straight on, is read")
    check(read(*picture(s2, angle=0.35, scale=3, at=(0.4, 0.55))) == s2, "turned 20°, smaller, off-centre: read")
    check(read(*picture(ss, ink=70, paper=190, scale=3)) == ss, "grey on grey (dim light): read")
    check(read(*picture(ss, invert=True, ink=0, paper=255)) == ss, "light on dark (some printed labels): read")

    z = ctx.eval("JSON.stringify(espQr.zwave(%r))" % ss)
    import json
    z = json.loads(z)
    check(z and z["code"] == ss, "zwave(): the code kept whole")
    check(z and z["pin"] == dsk[:5], "zwave(): the PIN is the DSK's first 5 digits")
    check(z and z["dsk"] == "-".join(dsk[i:i + 5] for i in range(0, 40, 5)), "zwave(): the DSK in blocks of 5")
    check(z and z["smartstart"] is True, "zwave(): version 01 is SmartStart")
    check(json.loads(ctx.eval("JSON.stringify(espQr.zwave(%r))" % s2))["smartstart"] is False, "zwave(): version 00 is S2 only")
    for bad in ("https://example.com/x", "MT:Y.K9042C00KA0648G00", "90" + "1" * 20, "91" + "1" * 60, ""):
        check(ctx.eval("espQr.zwave(%r)" % bad) is None, f"zwave(): not a Z-Wave code: {bad[:24]!r}")

    blank = bytearray([200, 200, 200, 255] * (64 * 64))
    check(read(blank, 64) is None, "a picture with no code: nothing")

    print(f"\n{len(failures)} failed" if failures else "\nall passed")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
