"""Puts the simulated farm on the air: runs on the PC that has the HackRF and the board on USB.

    python air_bridge.py --port COM11 [--gain 10] [--listen 4700]

One client (board_station.py, in the simulator container) sends "F <hex frame>" lines to transmit on LONG_FAST at
919.875 MHz, and "B <text>" lines for the serial port of the
board, and gets "S <ms>" when a frame has left, plus the "BENCH ..." and memory lines of the board. Needs numpy, pyserial and
hackrf_transfer. Keep the HackRF at least 2 m away from the board and never join them by cable.
"""
import argparse
import os
import queue
import socket
import subprocess
import tempfile
import threading
import time

import numpy as np
from board_soak import TROUBLE

SF, N, BW, FS, OFFSET, CR = 11, 2048, 250_000, 2_000_000, 500_000, 1
FREQ = 919_875_000
OVER = FS // BW
SYMBOL = N * OVER


def bit(v, i):
    return v >> i & 1


def hamming(n, cr):
    a, b, c, d = bit(n, 3), bit(n, 2), bit(n, 1), bit(n, 0)
    if cr == 1:
        return d << 4 | c << 3 | b << 2 | a << 1 | (a ^ b ^ c ^ d)
    return (d << 7 | c << 6 | b << 5 | a << 4 | (d ^ c ^ b) << 3 | (c ^ b ^ a) << 2 | (d ^ c ^ a) << 1 | (d ^ b ^ a)) >> (4 - cr)


def symbols(data):
    """LoRa coding of a frame with explicit header and CRC."""
    crc = 0
    for byte in data[:-2]:
        crc ^= byte << 8
        for _ in range(8):
            crc = (crc << 1 ^ (0x1021 if crc & 0x8000 else 0)) & 0xFFFF
    crc ^= data[-1] ^ data[-2] << 8
    h, l, f = len(data) >> 4, len(data) & 15, CR << 1 | 1
    check = [bit(h, 3) ^ bit(h, 2) ^ bit(h, 1) ^ bit(h, 0),
             bit(h, 3) ^ bit(l, 3) ^ bit(l, 2) ^ bit(l, 1) ^ bit(f, 0),
             bit(h, 2) ^ bit(l, 3) ^ bit(l, 0) ^ bit(f, 3) ^ bit(f, 1),
             bit(h, 1) ^ bit(l, 2) ^ bit(l, 0) ^ bit(f, 2) ^ bit(f, 1) ^ bit(f, 0),
             bit(h, 0) ^ bit(l, 1) ^ bit(f, 3) ^ bit(f, 2) ^ bit(f, 1) ^ bit(f, 0)]
    nibbles = [h, l, f, check[0], check[1] << 3 | check[2] << 2 | check[3] << 1 | check[4]]
    white = 0xFF
    for byte in data:
        nibbles += [(byte ^ white) & 15, (byte ^ white) >> 4]
        white = (white << 1 | (bit(white, 7) ^ bit(white, 5) ^ bit(white, 4) ^ bit(white, 3))) & 0xFF
    nibbles += [crc >> s & 15 for s in (0, 4, 8, 12)]
    out, header = [], True
    while nibbles:
        rows, cr = (SF - 2, 4) if header else (SF, CR)
        words = [hamming(n, cr) for n in (nibbles[:rows] + [0] * rows)[:rows]]
        nibbles = nibbles[rows:]
        for i in range(4 + cr):
            bits = [bit(words[(i - j - 1) % rows], 3 + cr - i) for j in range(rows)]
            if header:
                bits += [sum(bits) & 1, 0]
            value = int("".join(map(str, bits)), 2)
            gray = value
            for j in range(1, SF):
                gray ^= value >> j
            out.append((gray + 1) % N)
        header = False
    return out


def chirp(k):
    return 2 * np.pi * np.cumsum((k + np.arange(SYMBOL) / OVER) % N / N - 0.5) / OVER


def waveform(data):
    """Signed 8-bit IQ of a frame: 16 preamble symbols and the Meshtastic sync word 0x2b."""
    base = chirp(0)
    phase = [base] * 16 + [chirp(0x2 << 3), chirp(0xB << 3), -base, -base, -base[: SYMBOL // 4]]
    s = np.exp(1j * np.concatenate(phase + [chirp(k) for k in symbols(data)]))
    s *= 100 * np.exp(2j * np.pi * OFFSET / FS * np.arange(len(s)))
    s = np.concatenate([np.zeros(FS // 20), s, np.zeros(FS // 10)])
    iq = np.empty(2 * len(s), np.int8)
    iq[0::2], iq[1::2] = s.real.round(), s.imag.round()
    return iq


def main():
    import serial

    args = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    args.add_argument("--port", required=True)
    args.add_argument("--gain", type=int, default=10, help="transmit gain, 0-47 dB; the amplifier stays off")
    args.add_argument("--listen", type=int, default=4700)
    args.add_argument("--log", default="station.log")
    args = args.parse_args()
    out, frames, commands = queue.Queue(), queue.Queue(), queue.Queue()

    def board():
        link = None
        with open(args.log, "a", encoding="utf-8") as log:
            while True:
                try:
                    link = link or serial.Serial(args.port, 115200, timeout=0.1)
                    while not commands.empty():
                        link.write(commands.get().encode())
                    line = link.readline().decode(errors="replace").strip()
                except serial.SerialException:  # the USB port goes away when the board restarts
                    link = None
                    time.sleep(0.5)
                    continue
                if line:
                    log.write(f"{time.time():.3f} {line}\n")
                    log.flush()
                if line.startswith("BENCH ") or "Irrigation memory" in line or TROUBLE.search(line):
                    out.put(line)

    def air():
        path = os.path.join(tempfile.mkdtemp(), "frame.iq")
        while True:
            frame = frames.get()
            began = time.time()
            waveform(frame).tofile(path)
            done = subprocess.run(["hackrf_transfer", "-t", path, "-f", str(FREQ - OFFSET), "-s", str(FS), "-b", "1750000",
                                   "-a", "0", "-x", str(args.gain)], capture_output=True, text=True)
            if done.returncode:
                print(done.stderr[-300:], flush=True)
            out.put(f"S {int((time.time() - began) * 1000)}")

    threading.Thread(target=board, daemon=True).start()
    threading.Thread(target=air, daemon=True).start()
    server = socket.create_server(("127.0.0.1", args.listen))
    while True:
        client, _ = server.accept()
        print("client connected", flush=True)
        while not out.empty():
            out.get()

        def send(client=client):
            while True:
                line = out.get()
                try:
                    client.sendall((line + "\n").encode())
                except OSError:
                    return

        threading.Thread(target=send, daemon=True).start()
        try:
            for line in client.makefile():
                if line.startswith("F "):
                    frames.put(bytes.fromhex(line[2:]))
                elif line.startswith("B "):
                    commands.put(line[2:].strip() + "\n")
        except OSError:
            pass  # hung up without a goodbye
        client.close()
        out.put("")  # wakes the sender, which finds the socket closed
        print("client gone", flush=True)


if __name__ == "__main__":
    main()
