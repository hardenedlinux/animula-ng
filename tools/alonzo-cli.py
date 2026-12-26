#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Zero-dependency host CLI for the Animula Alonzo board (USB CDC ACM).

Speaks the unified 0xA1 0x5A framed protocol used over both USB and BLE:
  cmd <sexp>               Send a Lisp Listener command (e.g. '(info)')
  upload <file.lef>        Persistently write .lef to /SD: (kind=0)
  run-ram <file.lef>       Execute .lef from RAM without touching /SD: (kind=2)
  eval <scheme-expr>       Compile with local laco and execute in RAM (kind=2)
  upload-fw <firmware.bin> Stage /SD:/firmware.bin for Maker Bootloader (kind=1)
"""

import argparse
import os
import select
import struct
import subprocess
import sys
import tempfile
import termios
import time
import zlib

MAGIC0 = 0xA1
MAGIC1 = 0x5A
MAX_PAYLOAD = 240
CHUNK_SIZE = 200

FT_CONSOLE_TX = 0x01
FT_CONSOLE_RX = 0x02
FT_XFER_BEGIN = 0x10
FT_XFER_DATA = 0x11
FT_XFER_END = 0x12
FT_XFER_ABORT = 0x13
FT_ACK = 0x80
FT_NAK = 0x81

KIND_LEF_SD = 0
KIND_FIRMWARE = 1
KIND_LEF_RAM = 2


def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def encode_frame(ftype: int, seq: int, payload: bytes = b"") -> bytes:
    if len(payload) > MAX_PAYLOAD:
        raise ValueError(f"payload too large: {len(payload)} > {MAX_PAYLOAD}")
    body = struct.pack("<BBH", ftype, seq & 0xFF, len(payload)) + payload
    crc = crc16_ccitt(body)
    return bytes([MAGIC0, MAGIC1]) + body + struct.pack("<H", crc)


class FrameDecoder:
    def __init__(self) -> None:
        self.buf = bytearray()

    def feed(self, data: bytes):
        self.buf.extend(data)
        frames = []
        plain = bytearray()
        while self.buf:
            if self.buf[0] != MAGIC0:
                plain.append(self.buf.pop(0))
                continue
            if len(self.buf) < 2:
                break
            if self.buf[1] != MAGIC1:
                self.buf.pop(0)
                plain.append(self.buf.pop(0))
                continue
            if len(self.buf) < 6:
                break
            ftype, seq, length = struct.unpack_from("<BBH", self.buf, 2)
            if length > MAX_PAYLOAD:
                self.buf.pop(0)
                continue
            wire_len = 6 + length + 2
            if len(self.buf) < wire_len:
                break
            body = bytes(self.buf[2 : 6 + length])
            got_crc = struct.unpack_from("<H", self.buf, 6 + length)[0]
            del self.buf[:wire_len]
            if crc16_ccitt(body) != got_crc:
                continue
            frames.append((ftype, seq, body[4:]))
        return frames, bytes(plain)


class SerialLink:
    def __init__(self, port: str) -> None:
        self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        attrs = termios.tcgetattr(self.fd)
        attrs[0] = 0  # iflag
        attrs[1] = 0  # oflag
        attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        attrs[3] = 0  # lflag
        attrs[4] = termios.B115200
        attrs[5] = termios.B115200
        attrs[6][termios.VMIN] = 0
        attrs[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, attrs)
        termios.tcflush(self.fd, termios.TCIOFLUSH)
        self.dec = FrameDecoder()
        self.seq = 0

    def close(self) -> None:
        os.close(self.fd)

    def send(self, ftype: int, payload: bytes = b"") -> int:
        seq = self.seq & 0xFF
        self.seq = (self.seq + 1) & 0xFF
        pkt = encode_frame(ftype, seq, payload)
        view = memoryview(pkt)
        off = 0
        while off < len(view):
            _, w, _ = select.select([], [self.fd], [], 2.0)
            if not w:
                raise TimeoutError("serial write timeout")
            off += os.write(self.fd, view[off:])
        return seq

    def wait_ack(self, ref_seq: int, timeout: float = 5.0) -> None:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            rem = max(0.0, deadline - time.monotonic())
            r, _, _ = select.select([self.fd], [], [], rem)
            if not r:
                continue
            chunk = os.read(self.fd, 512)
            if not chunk:
                continue
            frames, _ = self.dec.feed(chunk)
            for ftype, _, payload in frames:
                if ftype == FT_CONSOLE_TX:
                    sys.stdout.buffer.write(payload)
                    sys.stdout.buffer.flush()
                elif ftype in (FT_ACK, FT_NAK) and len(payload) >= 2:
                    ack_ref, status = payload[0], payload[1]
                    if ack_ref == ref_seq:
                        if ftype == FT_ACK:
                            return
                        raise RuntimeError(f"device NAK seq={ref_seq} status={status}")
        raise TimeoutError(f"timed out waiting for ACK (seq={ref_seq})")

    def drain_console(self, timeout: float = 1.5, idle_gap: float = 0.25) -> None:
        deadline = time.monotonic() + timeout
        got_any = False
        last_rx = time.monotonic()
        while time.monotonic() < deadline:
            rem = min(0.1, max(0.0, deadline - time.monotonic()))
            r, _, _ = select.select([self.fd], [], [], rem)
            if r:
                chunk = os.read(self.fd, 512)
                if chunk:
                    frames, _ = self.dec.feed(chunk)
                    for ftype, _, payload in frames:
                        if ftype == FT_CONSOLE_TX:
                            sys.stdout.buffer.write(payload)
                            sys.stdout.buffer.flush()
                            got_any = True
                            last_rx = time.monotonic()
            elif got_any and (time.monotonic() - last_rx) >= idle_gap:
                break


def do_transfer(link: SerialLink, kind: int, data: bytes, name: str) -> None:
    name_b = name.encode("ascii")
    begin = struct.pack("<BIB", kind, len(data), len(name_b)) + name_b
    seq = link.send(FT_XFER_BEGIN, begin)
    link.wait_ack(seq, timeout=5.0)

    off = 0
    while off < len(data):
        chunk = data[off : off + CHUNK_SIZE]
        payload = struct.pack("<I", off) + chunk
        seq = link.send(FT_XFER_DATA, payload)
        link.wait_ack(seq, timeout=5.0)
        off += len(chunk)

    crc = zlib.crc32(data) & 0xFFFFFFFF
    seq = link.send(FT_XFER_END, struct.pack("<I", crc))
    link.wait_ack(seq, timeout=10.0)


def compile_scheme_expr(expr: str, laco_bin: str) -> bytes:
    with tempfile.TemporaryDirectory(prefix="alonzo-eval-") as td:
        scm_path = os.path.join(td, "eval.scm")
        lef_path = os.path.join(td, "eval.lef")
        with open(scm_path, "w", encoding="utf-8") as f:
            f.write(expr + "\n")
        res = subprocess.run(
            [laco_bin, "-o", lef_path, scm_path],
            capture_output=True,
            text=True,
        )
        if res.returncode != 0:
            raise RuntimeError(f"laco failed:\n{res.stderr}{res.stdout}")
        with open(lef_path, "rb") as f:
            return f.read()


def main() -> int:
    ap = argparse.ArgumentParser(description="Animula Alonzo host CLI")
    ap.add_argument(
        "-p", "--port", default="/dev/ttyACM0", help="serial device (default: /dev/ttyACM0)"
    )
    ap.add_argument(
        "--laco", default="laco", help="path to laco compiler (default: laco)"
    )
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_cmd = sub.add_parser("cmd", help="send an S-expression Listener command")
    p_cmd.add_argument("expr", help="command string, e.g. '(info)'")

    p_up = sub.add_parser("upload", help="upload .lef persistently to /SD:")
    p_up.add_argument("file", help="local .lef file")
    p_up.add_argument("--name", help="remote filename on /SD: (default: basename)")

    p_ram = sub.add_parser("run-ram", help="execute .lef directly in RAM")
    p_ram.add_argument("file", help="local .lef file")

    p_eval = sub.add_parser("eval", help="compile Scheme expression with laco and run in RAM")
    p_eval.add_argument("expr", help="Scheme expression, e.g. '(+ 20 22)'")

    p_fw = sub.add_parser("upload-fw", help="stage firmware.bin on /SD:")
    p_fw.add_argument("file", help="local zephyr.bin")

    args = ap.parse_args()
    link = SerialLink(args.port)
    try:
        if args.cmd == "cmd":
            line = (args.expr.strip() + "\n").encode("utf-8")
            link.send(FT_CONSOLE_RX, line)
            link.drain_console(timeout=3.0)
        elif args.cmd == "upload":
            with open(args.file, "rb") as f:
                data = f.read()
            name = args.name or os.path.basename(args.file)
            do_transfer(link, KIND_LEF_SD, data, name)
            print(f"uploaded {len(data)} bytes -> /SD:/{name}")
        elif args.cmd == "run-ram":
            with open(args.file, "rb") as f:
                data = f.read()
            do_transfer(link, KIND_LEF_RAM, data, "")
            link.drain_console(timeout=5.0)
        elif args.cmd == "eval":
            data = compile_scheme_expr(args.expr, args.laco)
            do_transfer(link, KIND_LEF_RAM, data, "")
            link.drain_console(timeout=5.0)
        elif args.cmd == "upload-fw":
            with open(args.file, "rb") as f:
                data = f.read()
            do_transfer(link, KIND_FIRMWARE, data, "firmware.bin")
            print(f"staged {len(data)} bytes -> /SD:/firmware.bin (run '(reset)' to apply)")
    finally:
        link.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
