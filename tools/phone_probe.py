#!/usr/bin/env python3
"""phone_probe.py - watch what a MAXVI X10i (MT6261) exposes on USB.

Read-only: this tool never opens a serial port, never sends USB data and
never touches the phone.  It only lists COM ports and USB devices (Windows)
and prints changes while you plug/unplug the phone.

Usage:
    python tools/phone_probe.py                 # one snapshot
    python tools/phone_probe.py --watch 60      # watch for 60 seconds
    python tools/phone_probe.py --json snap.json

What to look for (MediaTek vendor id 0x0E8D = 3725):
    0e8d:0003  MTK BootROM / preloader USB serial (COM port appears; held
               boot key or phone-off-without-battery usually needed)
    0e8d:2000  preloader (mass storage / charging mode)
    0e8d:2001  DA / MTP-like mode
    other      mass storage, modem, AT port, MTP...

License: MIT.
"""
import argparse
import json
import subprocess
import sys
import time

try:
    from serial.tools import list_ports
except Exception:  # pragma: no cover
    list_ports = None

MEDIATEK_VID = 0x0E8D


def com_ports():
    if list_ports is None:
        return []
    out = []
    for p in list_ports.comports():
        out.append({
            "device": p.device,
            "vid": p.vid,
            "pid": p.pid,
            "description": p.description,
            "hwid": p.hwid,
            "mediatek": p.vid == MEDIATEK_VID,
        })
    return sorted(out, key=lambda x: x["device"])


def usb_devices_windows():
    if sys.platform != "win32":
        return []
    ps = (
        "Get-PnpDevice -PresentOnly | "
        "Where-Object { $_.InstanceId -like 'USB\\*' } | "
        "Select-Object Status,Class,FriendlyName,InstanceId,Problem | ConvertTo-Json -Compress"
    )
    try:
        r = subprocess.run(
            ["powershell", "-NoProfile", "-NonInteractive", "-Command", ps],
            capture_output=True, timeout=25,
        )
    except Exception:
        return []
    text = r.stdout.decode("utf-8", errors="replace").strip()
    if not text:
        return []
    try:
        data = json.loads(text)
    except Exception:
        return []
    if isinstance(data, dict):
        data = [data]
    out = []
    for d in data:
        inst = (d.get("InstanceId") or "").upper()
        out.append({
            "instance": inst,
            "name": d.get("FriendlyName") or "",
            "class": d.get("Class") or "",
            "status": d.get("Status") or "",
            "problem": d.get("Problem") or "",
            "mediatek": "VID_0E8D" in inst,
        })
    return sorted(out, key=lambda x: x["instance"])


def snapshot():
    return {"time": time.strftime("%H:%M:%S"), "com": com_ports(), "usb": usb_devices_windows()}


def fmt_snapshot(s):
    lines = []
    lines.append("[%s] COM ports:" % s["time"])
    if not s["com"]:
        lines.append("    (none)")
    for c in s["com"]:
        vid = ("%04X" % c["vid"]) if c["vid"] is not None else "----"
        pid = ("%04X" % c["pid"]) if c["pid"] is not None else "----"
        flag = "  <== MEDIATEK" if c["mediatek"] else ""
        lines.append("    %-6s VID:%s PID:%s  %s%s" % (c["device"], vid, pid, c["description"], flag))
    if sys.platform == "win32":
        lines.append("[%s] USB devices:" % s["time"])
        if not s["usb"]:
            lines.append("    (none)")
        for d in s["usb"]:
            flag = "  <== MEDIATEK" if d["mediatek"] else ""
            prob = "" if d.get("problem") in ("", "CM_PROB_NONE") else "  [%s]" % d["problem"]
            lines.append("    %-9s %-58s %-6s %s%s%s" % (d["status"], d["instance"], d["class"], d["name"], prob, flag))
    return "\n".join(lines)


def key(s):
    return {c["device"] for c in s["com"]}, {d["instance"] for d in s["usb"]}


def diff(prev, cur):
    pc, pu = key(prev)
    cc, cu = key(cur)
    msgs = []
    for c in cur["com"]:
        if c["device"] not in pc:
            msgs.append("  + COM %s  %s  (VID %s PID %s)" % (c["device"], c["description"], c["vid"], c["pid"]))
    for c in prev["com"]:
        if c["device"] not in cc:
            msgs.append("  - COM %s  %s" % (c["device"], c["description"]))
    for d in cur["usb"]:
        if d["instance"] not in pu:
            msgs.append("  + USB %s  %s  %s" % (d["instance"], d["name"], d["class"]))
    for d in prev["usb"]:
        if d["instance"] not in cu:
            msgs.append("  - USB %s  %s" % (d["instance"], d["name"]))
    return msgs


def main():
    if sys.platform == "win32":
        try:
            import ctypes
            ctypes.windll.kernel32.SetConsoleOutputCP(65001)
        except Exception:
            pass
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--watch", type=float, default=0, metavar="SECONDS", help="watch for this many seconds and print changes")
    ap.add_argument("--interval", type=float, default=0.25, help="poll interval for --watch (default 0.25 s)")
    ap.add_argument("--json", metavar="FILE", help="write the last snapshot as JSON")
    ap.add_argument("--quiet", action="store_true", help="with --watch print only changes")
    args = ap.parse_args()

    prev = snapshot()
    if not args.watch:
        print(fmt_snapshot(prev))
    else:
        if not args.quiet:
            print(fmt_snapshot(prev))
            print("\nWatching for %.0f s. Plug/unplug the phone now (Ctrl+C to stop)..." % args.watch)
        end = time.time() + args.watch
        try:
            while time.time() < end:
                time.sleep(args.interval)
                cur = snapshot()
                msgs = diff(prev, cur)
                if msgs:
                    print("[%s]" % cur["time"])
                    for m in msgs:
                        print(m)
                    sys.stdout.flush()
                prev = cur
        except KeyboardInterrupt:
            pass
        print("\nFinal state:\n" + fmt_snapshot(prev))

    mt = [c for c in prev["com"] if c["mediatek"]] + [d for d in prev["usb"] if d["mediatek"]]
    if mt:
        print("\nMediaTek device(s) detected: %d. If a COM port is present, it is the "
              "BootROM/preloader port usable by tools/mtreader.py." % len(mt))
    elif not args.watch:
        print("\nNo MediaTek (VID 0E8D) device present right now.")
    if args.json:
        with open(args.json, "w", encoding="utf-8") as f:
            json.dump(prev, f, ensure_ascii=False, indent=2)
        print("Snapshot written to %s" % args.json)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
