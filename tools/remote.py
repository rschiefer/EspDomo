#!/usr/bin/env python3
"""Remote access to an EspDomo hub over the network (home Wi-Fi or Tailscale): no USB cable.

  tools/remote.py info                 firmware, build, uptime, memory, update state
  tools/remote.py log [-f]             the hub's log (the end of the previous boot's too); -f follows
  tools/remote.py upload [image.bin]   update the firmware (default: build/espdomo.bin), then
                                       check the hub restarted into it and confirmed it
  tools/remote.py reboot
  tools/remote.py crash [--full] [--erase]
                                       the last crash: backtrace with function names, from the
                                       ELF of the build that crashed (elf-archive/); --full also
                                       decodes the whole core dump (needs the ESP-IDF environment)
  tools/remote.py archive [--elf F]    keep an ELF under the start of its SHA-256 (every build
                                       does this: see CMakeLists.txt)

The hub is espdomo.local, or --host / $ESPDOMO_HOST. With a web password set, give it in
$ESPDOMO_PASSWORD (the user name is admin).
"""
import argparse
import base64
import glob
import hashlib
import http.client
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
ARCHIVE = os.path.join(ROOT, "elf-archive")
PROJECT = "espdomo"


class Hub:
    def __init__(self, host, password):
        self.host = host
        self.headers = {}
        if password:
            self.headers["Authorization"] = "Basic " + base64.b64encode(("admin:" + password).encode()).decode()

    def request(self, method, path, body=None, ctype="application/json", timeout=15):
        c = http.client.HTTPConnection(self.host, 80, timeout=timeout)
        h = dict(self.headers)
        if body is not None:
            h["Content-Type"] = ctype
        c.request(method, path, body=body, headers=h)
        r = c.getresponse()
        data = r.read()
        if r.status == 401:
            sys.exit("the hub wants its web password: set ESPDOMO_PASSWORD")
        return r.status, data

    def json(self, path, timeout=15):
        status, data = self.request("GET", path, timeout=timeout)
        if status != 200:
            raise OSError("%s: HTTP %d %s" % (path, status, data[:200].decode(errors="replace")))
        return json.loads(data)

    def status(self):
        return self.json("/api/status")


# --- builds -----------------------------------------------------------------

def image_elf_sha(path):
    """The first 8 bytes (hex) of the ELF SHA-256 in an image's app description."""
    with open(path, "rb") as f:
        head = f.read(32 + 256)
    if len(head) < 32 + 176 or head[0] != 0xE9:
        sys.exit("%s is not a firmware image (use the .bin, not the .elf)" % path)
    return head[32 + 144:32 + 152].hex()


def file_sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def archive_elf(elf, quiet=False):
    """elf-archive/<first 16 hex of its SHA-256>.elf (what the hub reports as elf_sha)."""
    if not os.path.exists(elf):
        return None
    sha = file_sha(elf)[:16]
    os.makedirs(ARCHIVE, exist_ok=True)
    dst = os.path.join(ARCHIVE, sha + ".elf")
    if not os.path.exists(dst):
        shutil.copyfile(elf, dst)
        if not quiet:
            print("archived %s as %s" % (os.path.relpath(elf, ROOT), os.path.relpath(dst, ROOT)))
    return sha


def find_elf(sha):
    if not sha:
        return None
    found = sorted(glob.glob(os.path.join(ARCHIVE, sha[:16] + "*.elf")))
    if found:
        return found[0]
    elf = os.path.join(BUILD, PROJECT + ".elf")
    if os.path.exists(elf) and file_sha(elf).startswith(sha[:16]):
        return elf
    return None


def find_tool(name):
    found = shutil.which(name)
    if found:
        return found
    hits = sorted(glob.glob(os.path.expanduser("~/.espressif/tools/xtensa-esp-elf/*/xtensa-esp-elf/bin/" + name)) +
                  glob.glob("/opt/esp/tools/xtensa-esp-elf/*/xtensa-esp-elf/bin/" + name))
    return hits[-1] if hits else None


# --- commands ---------------------------------------------------------------

def cmd_info(hub, a):
    st = hub.status()
    s, c = st.get("system", {}), st.get("controller", {})
    up = int(s.get("uptime_s", 0))
    print("firmware   %s (built %s), ESP-IDF %s" % (s.get("firmware"), s.get("built"), s.get("idf")))
    print("build      %s  boot %s" % (s.get("elf_sha"), s.get("boot_id")))
    print("partition  %s, update %s" % (s.get("partition"), s.get("ota_state")))
    print("uptime     %dd %02d:%02d:%02d, last reset: %s" % (up // 86400, up // 3600 % 24, up // 60 % 60, up % 60,
                                                          s.get("reset_reason")))
    print("memory     internal %d KB free (lowest %d KB), PSRAM %d KB free" % (
        s.get("heap_internal", 0) // 1024, s.get("heap_internal_min", 0) // 1024, s.get("heap_psram", 0) // 1024))
    w = s.get("wifi", {})
    print("wifi       %s" % ", ".join("%s %s" % (k, v) for k, v in w.items() if k in ("ssid", "ip", "rssi", "channel")))
    print("z-wave     %s, inclusion %s, %s nodes" % (c.get("state"), c.get("inclusion"), c.get("nodes")))
    try:
        h = hub.json("/api/diag/health")
        tasks = sorted(h.get("tasks", []), key=lambda t: t.get("stack_free", 1 << 30))[:5]
        print("tightest   " + ", ".join("%s %d B" % (t["name"], t["stack_free"]) for t in tasks))
        if h.get("crash_report"):
            print("crash      a crash report is kept: tools/remote.py crash")
    except OSError:
        pass


def print_lines(lines):
    for seq, t, text in lines:
        stamp = time.strftime("%H:%M:%S", time.localtime(t)) if t else "--:--:--"
        print("%s %s" % (stamp, text))
    sys.stdout.flush()


def cmd_log(hub, a):
    since, boot = 0, None
    while True:
        try:
            if a.follow:
                b = hub.status().get("system", {}).get("boot_id")
                if boot and b != boot:
                    print("==== the hub restarted ====")
                    since = 0
                boot = b
            j = hub.json("/api/diag/log?since=%d" % since)
            print_lines(j.get("lines", []))
            since = max(since, j.get("seq", since))
        except (OSError, http.client.HTTPException) as e:
            if not a.follow:
                raise
            print("(no answer: %s)" % e)
        if not a.follow:
            return
        time.sleep(1)


def wait_for(hub, cond, timeout, what):
    t0 = time.time()
    while time.time() - t0 < timeout:
        try:
            s = hub.status().get("system", {})
            if cond(s):
                return s
        except (OSError, http.client.HTTPException, ValueError):
            pass
        time.sleep(3)
    return None


def cmd_upload(hub, a):
    path = a.image or os.path.join(BUILD, PROJECT + ".bin")
    if not os.path.exists(path):
        sys.exit("%s not found: build first (idf.py build)" % path)
    new_sha = image_elf_sha(path)
    elf = os.path.join(BUILD, PROJECT + ".elf")
    if a.image is None and os.path.exists(elf) and file_sha(elf).startswith(new_sha):
        archive_elf(elf, quiet=True)
    st = hub.status()
    s, c = st.get("system", {}), st.get("controller", {})
    print("hub: build %s on %s (%s), up %d s" % (s.get("elf_sha"), s.get("partition"), s.get("ota_state"),
                                                s.get("uptime_s", 0)))
    if s.get("elf_sha") == new_sha and not a.force:
        sys.exit("the hub already runs this build (--force to send it anyway)")
    busy = []
    if c.get("inclusion") not in (None, "idle"):
        busy.append("Z-Wave inclusion (%s)" % c.get("inclusion"))
    nvm = (c.get("nvm_backup") or {}).get("state")
    if nvm not in (None, "idle", "done", "failed"):
        busy.append("Z-Wave stick backup (%s)" % nvm)
    try:
        cs = hub.json("/api/cams/setup").get("state")
        if cs in ("waiting", "joined", "hold", "configuring", "moving"):
            busy.append("camera setup (%s)" % cs)
    except OSError:
        pass
    if busy and not a.force:
        sys.exit("the hub is busy: %s. Try later (or --force)." % ", ".join(busy))

    data = open(path, "rb").read()
    conn = http.client.HTTPConnection(hub.host, 80, timeout=120)
    conn.putrequest("POST", "/api/system/ota")
    for k, v in hub.headers.items():
        conn.putheader(k, v)
    conn.putheader("Content-Type", "application/octet-stream")
    conn.putheader("Content-Length", str(len(data)))
    conn.endheaders()
    t0 = time.time()
    step = 16384
    for off in range(0, len(data), step):
        conn.send(data[off:off + step])
        done = min(off + step, len(data))
        rate = done / 1024 / max(time.time() - t0, 0.001)
        sys.stdout.write("\rupload %3d%%  %d KB/s " % (done * 100 // len(data), rate))
        sys.stdout.flush()
    r = conn.getresponse()
    msg = r.read().decode(errors="replace").strip()
    print("\n%d KB in %.0f s: %s" % (len(data) // 1024, time.time() - t0, msg))
    if r.status != 200:
        sys.exit(1)

    print("waiting for the hub to restart ...")
    s2 = wait_for(hub, lambda x: x.get("boot_id") != s.get("boot_id"), 180, "restart")
    if not s2:
        sys.exit("the hub did not come back within 3 minutes. If the new firmware fails it goes back to the "
                 "previous one by itself: check later with tools/remote.py info")
    if s2.get("elf_sha") != new_sha:
        sys.exit("the hub is running build %s, not %s: the update was rolled back (tools/remote.py log)"
                 % (s2.get("elf_sha"), new_sha))
    print("new firmware running on %s; waiting for it to confirm itself (60 s on the network) ..."
          % s2.get("partition"))
    s3 = wait_for(hub, lambda x: x.get("ota_state") != "pending" or x.get("elf_sha") != new_sha, 660, "confirm")
    if not s3 or s3.get("elf_sha") != new_sha or s3.get("ota_state") != "valid":
        sys.exit("the new firmware did not confirm itself (%s): the hub goes back to the previous one"
                 % ((s3 or {}).get("ota_state") or "no answer"))
    print("done: build %s confirmed" % new_sha)


def cmd_reboot(hub, a):
    status, data = hub.request("POST", "/api/system/reboot", body="{}")
    print(data.decode(errors="replace").strip())


def cmd_crash(hub, a):
    cd = hub.json("/api/diag/coredump")
    if not cd.get("present"):
        print("no crash report on the hub")
        return
    sha = cd.get("app_sha", "")
    print("crash in task %s, PC %s, build %s%s" % (cd.get("task"), cd.get("pc"), sha or "?",
                                                   " (backtrace corrupted)" if cd.get("backtrace_corrupted") else ""))
    if "exc_cause" in cd:
        print("exception cause %s, address %s" % (cd.get("exc_cause"), cd.get("exc_vaddr")))
    elf = find_elf(sha)
    addrs = [cd.get("pc")] + [x for x in cd.get("backtrace", []) if x != cd.get("pc")]
    a2l = find_tool("xtensa-esp32s3-elf-addr2line")
    if elf and a2l:
        print("names from %s:" % os.path.relpath(elf, ROOT))
        out = subprocess.run([a2l, "-pfiaC", "-e", elf] + addrs, capture_output=True, text=True).stdout
        print("  " + out.strip().replace("\n", "\n  "))
    else:
        print("no ELF of build %s here (elf-archive/): addresses only%s" % (sha, "" if a2l else ", and no addr2line"))
        print("  " + " ".join(addrs))
    if a.full:
        status, dump = hub.request("GET", "/api/diag/coredump.elf", timeout=60)
        if status == 200:
            os.makedirs(ARCHIVE, exist_ok=True)
            path = os.path.join(ARCHIVE, "coredump-%s.bin" % time.strftime("%Y%m%d-%H%M%S"))
            open(path, "wb").write(dump)
            print("core dump saved: %s" % os.path.relpath(path, ROOT))
            if elf:
                cmd = [sys.executable, "-m", "esp_coredump", "info_corefile", "-t", "raw", "-c", path, elf]
                gdb = find_tool("xtensa-esp32s3-elf-gdb")
                if gdb:
                    cmd[3:3] = ["--gdb", gdb]
                subprocess.run(cmd)
    if a.erase:
        status, data = hub.request("POST", "/api/diag/coredump/erase", body="{}")
        print(data.decode(errors="replace").strip())


def cmd_archive(hub, a):
    sha = archive_elf(a.elf or os.path.join(BUILD, PROJECT + ".elf"), quiet=a.quiet)
    if not sha:
        sys.exit("no ELF to archive")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", help="the hub's address (default $ESPDOMO_HOST or espdomo.local)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info")
    p = sub.add_parser("log")
    p.add_argument("-f", "--follow", action="store_true")
    p = sub.add_parser("upload")
    p.add_argument("image", nargs="?")
    p.add_argument("--force", action="store_true", help="send it even if the hub is busy or runs this build")
    sub.add_parser("reboot")
    p = sub.add_parser("crash")
    p.add_argument("--full", action="store_true", help="download and decode the whole core dump")
    p.add_argument("--erase", action="store_true", help="erase the crash report on the hub afterwards")
    p = sub.add_parser("archive")
    p.add_argument("--elf")
    p.add_argument("--quiet", action="store_true")
    a = ap.parse_args()

    hub = None
    if a.cmd != "archive":
        hub = Hub(a.host or os.environ.get("ESPDOMO_HOST") or "espdomo.local", os.environ.get("ESPDOMO_PASSWORD"))
    try:
        globals()["cmd_" + a.cmd](hub, a)
    except (OSError, http.client.HTTPException) as e:
        sys.exit("%s: %s" % (hub.host if hub else "", e))
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
