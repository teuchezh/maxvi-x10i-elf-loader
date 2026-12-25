#!/usr/bin/env python3
"""ram_boot.py - upload a small stub to MT6261 on-chip SRAM via BootROM and run it.

This is the first RAM-only test for the MAXVI X10i.  It follows the sequence
used by the Fernly project (github.com/theverygaming/fernly6261): after the
BootROM handshake it disables the watchdog, remaps flash away from address 0,
uploads a stub with command 0xD7 and starts it with command 0xD5.

Nothing is written to flash.  A power cycle (battery pull) restores the phone
regardless of the stub's behaviour.

Default stub: tools/stubs/stage1_fernly.bin (Fernly stage 1, linked at
0x70009000).  When it starts it prints

    Fernly stage 1 loader for 6261
    Write four bytes of program size, then write program data...
    >

on the same USB serial port.  Seeing that '>' banner proves that our code is
executing on the phone.

Usage:
    python tools/ram_boot.py COM16
    python tools/ram_boot.py COM16 --stub tools/stubs/stage1_fernly.bin
    python tools/ram_boot.py --selftest

Start the command first, then put the phone into BootROM mode:
    phone off -> hold green Call key -> plug USB cable -> hold 3-5 s.
"""
import argparse
import os
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_STUB = os.path.join(HERE, "stubs", "stage1_fernly.bin")
STUB_ADDR = 0x70009000

BANNER = bytes([0xA0, 0x0A, 0x50, 0x05])
BANNER_RESP = bytes([0x5F, 0xF5, 0xAF, 0xFA])


class ProtoError(RuntimeError):
    pass


def payload_checksum(tx):
    """XOR of 16-bit little-endian words; for odd length the last byte is the
    low byte of a final word with a zero high byte.  This matches the BootROM:
    stub 4193 bytes with last byte ^= 0xFF -> device 0x7A1C."""
    v = 0
    for i in range(0, len(tx), 2):
        v ^= tx[i] | ((tx[i + 1] << 8) if i + 1 < len(tx) else 0)
    return v & 0xFFFF


class Link:
    """Byte link to the BootROM (wrap pyserial.Serial or an in-memory fake)."""

    def __init__(self, ser):
        self.s = ser

    def write(self, data):
        self.s.write(data)

    def read(self, n):
        data = self.s.read(n)
        if len(data) != n:
            raise ProtoError("timeout: wanted %d bytes, got %d (%s)" % (n, len(data), data.hex()))
        return data

    def xfer(self, data):
        """Write data and read the same number of bytes (BootROM echo)."""
        self.write(data)
        return self.read(len(data))

    def drain(self):
        out = b""
        try:
            while True:
                b = self.s.read(256)
                if not b:
                    break
                out += b
        except Exception:
            pass
        return out


class Bootrom:
    def __init__(self, link, log=print):
        self.l = link
        self.log = log

    def hello(self):
        for tx, rx in zip(BANNER, BANNER_RESP):
            self.l.write(bytes([tx]))
            r = self.l.read(1)
            if r != bytes([rx]):
                raise ProtoError("banner: sent 0x%02X, wanted 0x%02X, got %s" % (tx, rx, r.hex()))
            self.log("  handshake %02X -> %02X ok" % (tx, rx))

    def cmd(self, c):
        r = self.l.xfer(bytes([c]))
        if r != bytes([c]):
            raise ProtoError("command 0x%02X was not echoed (got %s)" % (c, r.hex()))

    def _echo(self, data):
        r = self.l.xfer(data)
        if r != data:
            raise ProtoError("echo mismatch: sent %s, got %s" % (data.hex(), r.hex()))

    def get_i16(self):
        return struct.unpack(">H", self.l.read(2))[0]

    def get_i32(self):
        return struct.unpack(">I", self.l.read(4))[0]

    # --- reads/writes: framing known to work on this phone (mtreader) ------
    def read16_old(self, addr, nwords):
        """Command 0xA2: read 16-bit words, bytes come back swapped per word."""
        r = self.l.xfer(b"\xA2" + struct.pack(">II", addr, nwords))
        if r != b"\xA2" + struct.pack(">II", addr, nwords):
            raise ProtoError("read16 echo mismatch: %s" % r.hex())
        data = self.l.read(nwords * 2)
        out = bytearray(data)
        for i in range(0, len(out) - 1, 2):
            out[i], out[i + 1] = out[i + 1], out[i]
        return bytes(out)

    def write16_new(self, addr, value):
        """Command 0xD2: parameters are echoed, then status, then value echo, status."""
        self.cmd(0xD2)
        self._echo(struct.pack(">II", addr, 1))
        st1 = self.l.read(2)
        val = struct.pack(">H", value & 0xFFFF)
        self.l.write(val)
        echo = self.l.read(2)
        st2 = self.l.read(2)
        if st1 != b"\x00\x01" or echo != val or st2 != b"\x00\x01":
            raise ProtoError("write16(0x%08X, 0x%04X): status %s, echo %s, status %s"
                             % (addr, value, st1.hex(), echo.hex(), st2.hex()))

    def write32_new(self, addr, value):
        """Command 0xD4: parameters are echoed, then status, then value echo, status."""
        self.cmd(0xD4)
        self._echo(struct.pack(">II", addr, 1))
        st1 = self.l.read(2)
        val = struct.pack(">I", value & 0xFFFFFFFF)
        self.l.write(val)
        echo = self.l.read(4)
        st2 = self.l.read(2)
        if st1 != b"\x00\x01" or echo != val or st2 != b"\x00\x01":
            raise ProtoError("write32(0x%08X, 0x%08X): status %s, echo %s, status %s"
                             % (addr, value, st1.hex(), echo.hex(), st2.hex()))

    # --- send-and-jump (Fernly framing, echoed parameters) -----------------
    def send_da(self, addr, blob):
        # The BootROM stores the LAST payload byte XORed with 0xFF (we send it
        # that way because the BROM checksum is computed over what it receives
        # and the protocol expects the XORed byte).  Without padding, a payload
        # ending in 0xFF would have it turned into 0x00 in memory and corrupt
        # its last literal/pool word.  Four zero pad bytes absorb the flip.
        blob = bytes(blob) + b"\x00\x00\x00\x00"
        self.log("  send_da: addr=0x%08X size=%d (+4 pad bytes)" % (addr, len(blob)))
        self.cmd(0xD7)
        self._echo(struct.pack(">II", addr, len(blob)))
        self._echo(struct.pack(">I", 2))        # "signature length" field
        st = self.get_i16()
        self.log("  send_da: first status 0x%04X" % st)
        if st != 0:
            raise ProtoError("send_da rejected, status 0x%04X" % st)
        tx = bytearray(blob)
        tx[-1] ^= 0xFF
        self.l.write(bytes(tx))
        csum = self.get_i16()
        calc = payload_checksum(tx)
        self.log("  send_da: checksum device=0x%04X our=0x%04X %s"
                 % (csum, calc, "ok" if csum == calc else "MISMATCH"))
        fin = self.get_i16()
        if fin != 0:
            raise ProtoError("send_da final status 0x%04X" % fin)
        if csum != calc:
            raise ProtoError("send_da checksum mismatch")

    def jump(self, addr):
        self.log("  jump: addr=0x%08X" % addr)
        self.cmd(0xD5)
        self._echo(struct.pack(">I", addr))
        st = self.get_i16()
        self.log("  jump: status 0x%04X" % st)
        if st != 0:
            raise ProtoError("jump rejected, status 0x%04X" % st)


def wait_banner(ser, marker=b">", timeout=15.0, live=False):
    """Read whatever the stub prints until `marker` appears or timeout.

    With live=True incoming text is written to stdout immediately and a dot
    is printed every second of silence, so the user can see the script is
    still waiting (and sees a banner the moment it arrives)."""
    end = time.time() + timeout
    buf = b""
    text = ""
    next_tick = time.time() + 1.0
    while time.time() < end:
        try:
            chunk = ser.read(256)
        except Exception as e:  # port was closed/re-enumerated
            text += "\n[read error: %r]" % (e,)
            break
        if chunk:
            buf += chunk
            t = chunk.decode("utf-8", errors="replace")
            text += t
            if live:
                sys.stdout.write(t)
                sys.stdout.flush()
            if marker in buf:
                return True, text
        elif live and time.time() >= next_tick:
            sys.stdout.write(".")
            sys.stdout.flush()
            next_tick = time.time() + 1.0
    return (marker in buf), text


def collect_output(ser, timeout, live=True):
    """Read everything the phone sends for `timeout` seconds (or until the
    port disappears, e.g. when the stage-2 stub resets the phone)."""
    end = time.time() + timeout
    buf = b""
    err = None
    next_tick = time.time() + 1.0
    while time.time() < end:
        try:
            chunk = ser.read(256)
        except Exception as e:
            err = repr(e)
            break
        if chunk:
            buf += chunk
            if live:
                sys.stdout.write(chunk.decode("utf-8", errors="replace"))
                sys.stdout.flush()
        elif live and time.time() >= next_tick:
            sys.stdout.write(".")
            sys.stdout.flush()
            next_tick = time.time() + 1.0
    return buf.decode("utf-8", errors="replace"), err


def wait_for_reboot(timeout=25.0):
    """After the reset probe is started: watch USB until the phone is back in
    its normal firmware (MediaTek PID_0002 USB Mass Storage appears)."""
    import phone_probe

    print("Waiting for the phone to reboot into the stock firmware (up to %.0f s)..." % timeout)
    sys.stdout.flush()
    start = time.time()
    prev = phone_probe.snapshot()
    seen_gone = False
    while time.time() - start < timeout:
        time.sleep(0.7)
        cur = phone_probe.snapshot()
        for m in phone_probe.diff(prev, cur):
            print(m)
        sys.stdout.flush()
        prev = cur
        mt = [d for d in cur["usb"] if d["mediatek"]]
        if not mt:
            seen_gone = True
        if any("PID_0002" in d["instance"] for d in mt):
            print("\nSUCCESS: phone rebooted into the stock firmware (MTK USB Mass Storage PID_0002 is back).")
            print("The stub executed: our code ran in RAM at 0x70009000. Nothing was written to flash.")
            return 0
    print("\nNo reboot observed within %.0f s (stub probably did not execute, or the reset did not happen)." % timeout)
    print("Pull the battery for a few seconds to restore the phone. No flash was touched.")
    return 3


def capture_output(ser, timeout, out_path, marker=b"# >"):
    """Read raw bytes coming from the stub for `timeout` seconds (or until the
    fake banner appears), save them to out_path and print a short summary."""
    end = time.time() + timeout
    data = b""
    ok = False
    ser.timeout = 0.3
    last = time.time()
    while time.time() < end:
        try:
            chunk = ser.read(4096)
        except Exception as e:
            print("\n[read error: %r]" % (e,))
            break
        if chunk:
            data += chunk
            if marker in data:
                ok = True
                break
        elif time.time() - last >= 1.0:
            sys.stdout.write("." if data else "_")   # . = data flowing, _ = silence
            sys.stdout.flush()
            last = time.time()
    print()
    with open(out_path, "wb") as f:
        f.write(data)
    head = data[:160].decode("latin1", errors="replace").replace("\r", "")
    print("Captured %d bytes -> %s" % (len(data), out_path))
    print("First bytes: %r" % (head,))
    if ok:
        print("SUCCESS: fake banner '# >' seen: the stub ran and used the BootROM's own USB output.")
        return 0
    print("INCOMPLETE: no '# >' banner (stub may have crashed or BootROM function addresses differ).")
    print("Power-cycle the phone (pull the battery) to leave BootROM mode.")
    return 3


def run_hardware(port, stub_path, banner_timeout, baud, reset_probe=False,
                 capture_path=None, capture_timeout=25.0,
                 stage2_path=None, stage2_timeout=10.0, elf_path=None):
    import serial  # pyserial

    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass
    if len(stub_path) == 0:
        raise SystemExit("empty stub path")
    blob = open(stub_path, "rb").read()
    if not (16 <= len(blob) <= 0x6000):
        raise SystemExit("stub size %d looks wrong for on-chip SRAM" % len(blob))
    if STUB_ADDR + len(blob) > 0x7000B000:
        raise SystemExit("stub overlaps the stack at 0x7000A000+")

    print("Stub: %s (%d bytes) -> 0x%08X" % (stub_path, len(blob), STUB_ADDR))
    print("Turn the phone OFF, hold the green Call key, plug the USB cable in,")
    print("and keep holding the key for 3-5 seconds.\n")

    ser = None
    while ser is None:
        try:
            ser = serial.Serial(port, baud, timeout=0.15, write_timeout=2.0, rtscts=True, dsrdtr=True)
        except Exception:
            time.sleep(0.05)
    link = Link(ser)
    br = Bootrom(link)
    try:
        # 1. handshake: retry 0xA0 until 0x5F
        deadline = time.time() + 20.0
        while True:
            if time.time() > deadline:
                raise ProtoError("no BootROM answer on %s" % port)
            try:
                ser.timeout = 0.15
                ser.write(b"\xA0")
                r = ser.read(1)
            except Exception as e:
                raise ProtoError("port error during handshake: %r" % (e,))
            if r == b"\x5F":
                break
        print("BootROM answered 0x5F")
        for tx, rx in zip(BANNER[1:], BANNER_RESP[1:]):
            ser.write(bytes([tx]))
            r = ser.read(1)
            if r != bytes([rx]):
                raise ProtoError("banner: wanted %02X got %s" % (rx, r.hex()))
        print("Banner handshake complete")

        ser.timeout = 2.0
        ser.reset_input_buffer()
        chip = struct.unpack("<H", br.read16_old(0x80000008, 1))[0]
        hw = struct.unpack("<H", br.read16_old(0x80000000, 1))[0]
        print("Chip ID: 0x%04X   hardware config: 0x%04X" % (chip, hw))
        if chip != 0x6261:
            raise ProtoError("unexpected chip id 0x%04X" % chip)

        br.write16_new(0xA0030000, 0x2200)   # disable system watchdog
        print("Watchdog disabled")
        br.write32_new(0xA0510000, 2)        # remap flash away from 0
        print("Address remap set (0xA0510000 = 2)")

        br.send_da(STUB_ADDR, blob)
        ser.reset_input_buffer()
        br.jump(STUB_ADDR)
        if capture_path:
            print("Stub started; capturing its output (up to %.0f s)..." % capture_timeout)
            sys.stdout.flush()
            return capture_output(ser, capture_timeout, capture_path)
        if reset_probe:
            print("Reset probe started; releasing the port and watching USB for a reboot...")
            sys.stdout.flush()
            try:
                ser.close()
            except Exception:
                pass
            ser = None
            return wait_for_reboot(30.0)
        print("Jumped, waiting for stub banner (up to %.0f s)..." % banner_timeout)
        print("---- output from phone ----")
        sys.stdout.flush()
        ser.timeout = 0.2
        ok, text = wait_banner(ser, b">", banner_timeout, live=True)
        print("\n---------------------------")
        if ok:
            print("SUCCESS: stub is running on the phone and printed the '>' prompt.")
            if not stage2_path:
                print("The phone now waits in RAM for a stage-2 image; nothing was written to flash.")
                print("To go back: unplug the cable and pull the battery for a few seconds.")
                return 0
            payload = open(stage2_path, "rb").read()
            # usb_loader_hi.bin loads stage 2 to 0x70006800; SRAM is usable up to
            # 0x7000AFF0 (stage2 stack top), so the window is 0x47F0 bytes.
            if not (1 <= len(payload) <= 0x47F0):
                print("stage2 size %d does not fit the 0x70006800..0x7000AFF0 window" % len(payload))
                return 4
            # 4 pad bytes: with odd-sized payloads the last byte of the usb_uart_read
            # transfer has been observed to come through as 0 (memprobe lost the final
            # 'F' of its digits table).  The padding absorbs that, and also keeps the
            # payload's end away from the top of the window.
            payload += b"\x00\x00\x00\x00"
            ser.reset_input_buffer()
            ser.write(struct.pack("<I", len(payload)))   # 4-byte little-endian size
            ser.write(payload)
            ser.flush()
            print("Sent stage 2: %s (%d bytes + 4 pad) -> 0x70006000." % (stage2_path, len(payload) - 4))
            if elf_path:
                print("Waiting for the stage2 READY prompt (up to 12 s)...")
                sys.stdout.flush()
                ok_ready, _ = wait_banner(ser, b"READY", 12.0, live=True)
                print()
                sys.stdout.flush()
                if not ok_ready:
                    print("FAILED: stage2 did not print READY.")
                    return 3
                elf = open(elf_path, "rb").read()
                print("Sending ELF: %s (%d bytes): 4-byte size first, then data" % (elf_path, len(elf)))
                sys.stdout.flush()
                print("---- stage 2 output ----")
                sys.stdout.flush()
                text2 = ""
                try:
                    ser.write(struct.pack("<I", len(elf)))
                except Exception as e:
                    print("write(size) failed: %r" % (e,))
                    return 3
                # The stub prints "[stage2] ELF size: ..." and "receiving ..."
                # between reading the size and reading the ELF.  BootROM
                # usb_uart_write/flush needs the host to drain those bytes;
                # if we just block in write(elf) the stub never reaches its
                # usb_uart_read and the write times out.  Drain until
                # "receiving" shows up (or 2 s pass), then send the ELF.
                deadline = time.time() + 2.0
                while time.time() < deadline:
                    try:
                        chunk = ser.read(256)
                    except Exception as e:
                        print("\n[read error: %r]" % (e,))
                        break
                    if chunk:
                        s = chunk.decode("utf-8", errors="replace")
                        text2 += s
                        sys.stdout.write(s)
                        sys.stdout.flush()
                        if "receiving" in text2:
                            break
                try:
                    ser.write(elf)
                    ser.flush()
                except Exception as e:
                    print("\nwrite(ELF) failed: %r" % (e,))
                    print("(no flash was touched; power-cycle the phone)")
                    return 3
                print("\n[host] sent %d ELF bytes, reading output (up to %.0f s)..." % (len(elf), stage2_timeout))
                sys.stdout.flush()
                text3, err2 = collect_output(ser, stage2_timeout, live=True)
                text2 += text3
                print("\n------------------------")
                if err2:
                    print("(port closed while reading: %s - normal if stage 2 reset the phone)" % err2)
                if len(text2.strip()) == 0:
                    print("FAILED: no output after sending the ELF.")
                    return 3
                print("STAGE2 DONE: %d bytes of output received." % len(text2))
                return 0
            print("Reading stage-2 output (up to %.0f s)..." % stage2_timeout)
            print("---- stage 2 output ----")
            sys.stdout.flush()
            text2, err2 = collect_output(ser, stage2_timeout, live=True)
            print("\n------------------------")
            if err2:
                print("(port closed while reading: %s - normal if stage 2 reset the phone)" % err2)
            if len(text2.strip()) == 0:
                print("FAILED: stage 2 produced no output.")
                return 3
            print("STAGE2 DONE: %d bytes of output received from stage 2." % len(text2))
            return 0
        print("FAILED: no '>' banner within %.0f s. No flash was touched; power-cycle the phone." % banner_timeout)
        return 3
    finally:
        try:
            if ser is not None:
                ser.close()
        except Exception:
            pass


class FakeBootromSerial:
    """In-memory BootROM model used only by --selftest (no hardware)."""

    def __init__(self, stub):
        self.stub = stub
        self.rx = bytearray()    # bytes the host will read
        self.buf = bytearray()   # parameter bytes being collected
        self.sent = bytearray()  # payload bytes of send_da
        self.mode = "idle"
        self.hello_idx = 0
        self.addr = self.size = 0
        self.jumped = False
        self.timeout = 0.2
        self.hello_resp = [0x5F, 0xF5, 0xAF, 0xFA]
        self.hello_next = [0x0A, 0x50, 0x05]

    def _reply(self, data):
        self.rx += data

    def write(self, data):
        for b in data:
            self._feed(b)

    def _feed(self, b):
        m = self.mode
        if m == "hello":
            self._reply(bytes([self.hello_resp[self.hello_idx]]))
            self.hello_idx += 1
            if self.hello_idx == 4:
                self.mode = "idle"
            return
        if m == "idle":
            if b == 0xA0:
                self._reply(b"\x5F")
                self.mode = "hello"
                self.hello_idx = 1
                return
            self._reply(bytes([b]))
            self.cmd = b
            self.buf = bytearray()
            if b == 0xA2:
                self.mode = "r16"
            elif b == 0xD2:
                self.mode = "w16a"
            elif b == 0xD4:
                self.mode = "w32a"
            elif b == 0xD7:
                self.mode = "da"
            elif b == 0xD5:
                self.mode = "d5a"
            else:
                raise AssertionError("fake: unknown command %02X" % b)
            return
        if m in ("r16", "w16a", "w32a", "da", "d5a"):
            self.buf.append(b)
            self._reply(bytes([b]))
            n = {"r16": 8, "w16a": 8, "w32a": 8, "da": 12, "d5a": 4}[m]
            if len(self.buf) < n:
                return
            if m == "r16":
                addr, _ = struct.unpack(">II", bytes(self.buf))
                val = 0x6261 if addr == 0x80000008 else 0x1234
                self._reply(struct.pack("<H", val)[::-1])
                self.mode = "idle"
            elif m == "w16a":
                self._reply(b"\x00\x01")
                self.mode = "w16d"
                self.buf = bytearray()
            elif m == "w32a":
                self._reply(b"\x00\x01")
                self.mode = "w32d"
                self.buf = bytearray()
            elif m == "da":
                self.addr, self.size, _sig = struct.unpack(">III", bytes(self.buf))
                self.sent = bytearray()
                self._reply(b"\x00\x00")
                self.mode = "dad"
            elif m == "d5a":
                self.jumped = True
                self._reply(b"\x00\x00")
                self._reply(b"Fernly stage 1 loader for 6261\r\nWrite four bytes...\r\n>")
                self.mode = "idle"
            return
        if m in ("w16d", "w32d"):
            self.buf.append(b)
            if len(self.buf) == (2 if m == "w16d" else 4):
                self._reply(bytes(self.buf))   # value echo
                self._reply(b"\x00\x01")       # status
                self.mode = "idle"
            return
        if m == "dad":
            self.sent.append(b)
            if len(self.sent) == self.size:
                tx = bytes(self.sent)
                self._reply(struct.pack(">H", payload_checksum(tx)))
                self._reply(b"\x00\x00")
                self.mode = "idle"

    def read(self, n):
        out = bytes(self.rx[:n])
        del self.rx[:n]
        return out

    def reset_input_buffer(self):
        self.rx.clear()

    def close(self):
        pass


def selftest():
    stub = open(DEFAULT_STUB, "rb").read()
    fake = FakeBootromSerial(stub)
    link = Link(fake)
    br = Bootrom(link, log=lambda *a: None)
    for tx, rx in zip(BANNER, BANNER_RESP):
        fake.write(bytes([tx]))
        assert fake.read(1) == bytes([rx]), "banner response"
    chip = struct.unpack("<H", br.read16_old(0x80000008, 1))[0]
    assert chip == 0x6261, hex(chip)
    br.write16_new(0xA0030000, 0x2200)
    br.write32_new(0xA0510000, 2)
    fake.reset_input_buffer()
    br.send_da(STUB_ADDR, stub)
    br.jump(STUB_ADDR)
    ok, text = wait_banner(fake, b">", 2.0)
    assert ok and "Fernly stage 1" in text
    wire = stub + b"\x00\x00\x00\x00"
    assert fake.addr == STUB_ADDR and fake.size == len(wire) and fake.jumped
    assert bytes(fake.sent[:-1]) == wire[:-1] and fake.sent[-1] == (wire[-1] ^ 0xFF)
    print("selftest OK: framing, checksum, jump, banner; stub size", len(stub))
    return 0

def main():
    if sys.platform == "win32":
        try:
            import ctypes
            ctypes.windll.kernel32.SetConsoleOutputCP(65001)
        except Exception:
            pass
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port", nargs="?", help="BootROM COM port (e.g. COM16)")
    ap.add_argument("--stub", default=DEFAULT_STUB, help="stub binary (default: Fernly stage 1)")
    ap.add_argument("--banner-timeout", type=float, default=15.0)
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--reset-probe", action="store_true",
                    help="stub resets the phone instead of printing a banner; watch USB for the reboot")
    ap.add_argument("--capture", metavar="FILE", help="capture raw stub output into FILE (BootROM dump)")
    ap.add_argument("--capture-timeout", type=float, default=25.0)
    ap.add_argument("--stage2", metavar="FILE",
                    help="after the banner, send 4-byte size + FILE as stage 2 (loaded at 0x70006000)")
    ap.add_argument("--stage2-timeout", type=float, default=10.0)
    ap.add_argument("--elf", metavar="FILE",
                    help="with a loader-shell stage2: after its READY prompt send 4-byte size + ELF file")
    ap.add_argument("--selftest", action="store_true", help="run host-side protocol self-test, no hardware")
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    if not a.port:
        ap.error("port is required (or use --selftest)")
    if a.reset_probe and a.stub == DEFAULT_STUB:
        a.stub = os.path.join(HERE, "stubs", "reset_probe.bin")
    if a.capture and a.stub == DEFAULT_STUB:
        a.stub = os.path.join(HERE, "stubs", "dump_bootrom_stub.bin")
    return run_hardware(a.port, a.stub, a.banner_timeout, a.baud, reset_probe=a.reset_probe,
                        capture_path=a.capture, capture_timeout=a.capture_timeout,
                        stage2_path=a.stage2, stage2_timeout=a.stage2_timeout,
                        elf_path=a.elf)


if __name__ == "__main__":
    raise SystemExit(main())
