"""Virtual farm: one real firmware process per node, on a shared simulated clock, radio and set of pins.

The protocol is described in src/platform/portduino/irrigation_sim/IrrigationSim.cpp.
"""
import json
import os
import random
import shutil
import signal
import socket
import struct
import subprocess

US = 1_000_000
STEP_US = 200_000  # below the airtime of the shortest frame, so a frame always lands after the current step
FINE_US = 20_000  # below the 44 ms slot of the radio, so that a node hears the others before it talks
BOOT_US = 500_000
EPOCH0 = 1893456000  # farm time 0: 2030-01-01 00:00 UTC
REAL_TIMEOUT_S = 60  # a node that computes for this long without waiting is hung

VALVES = [(16, 17), (4, 13)]
DIN = [35, 36, 39, 15]
GPO = [2, 12]
SENSOR = [32, 33]
BTN = 0
LED = 25
MAX_PULSE_MS = 600
PUBLIC_KHZ = 919_875  # LongFast in region ANZ
HARD_LIMIT_S = 120 * 60 + 30  # firmware ceiling for any output

# Status observers call a method of a base class of the same object: valid, and printing that report leaks in the sanitizer
UBSAN_SKIP = os.path.join(os.path.dirname(os.path.abspath(__file__)), "ubsan.supp")

ESTACAO, GATEWAY, REPETIDOR, SERVICO = range(4)


class Violation(AssertionError):
    pass


class Node:
    def __init__(self, farm, name, index, vbat=1280, millis=0):
        self.farm, self.name, self.index = farm, name, index
        self.vbat, self.millis = vbat, millis
        self.dir = os.path.join(farm.dir, name)
        self.num = 0
        self.inputs = {}
        self.reset_outputs()
        self.valve_open = [False, False]  # latching: keeps its position without power
        self.valve_since = [0, 0]
        self.led_on = []  # times the status LED lit up
        self.boots = 0
        self.server = None  # remote.Server, for a gateway with remote access
        self.proc = self.sock = None
        self.start()

    def reset_outputs(self):
        self.pins = {}
        self.pin_since = {}

    def start(self):
        ours, theirs = socket.socketpair()
        os.makedirs(self.dir, exist_ok=True)
        env = dict(os.environ, IRRIGATION_SIM_FD=str(theirs.fileno()), IRRIGATION_SIM_VBAT=str(self.vbat),
                   IRRIGATION_SIM_MILLIS=str(self.millis),
                   ASAN_OPTIONS="exitcode=98:detect_leaks=1:abort_on_error=0", UBSAN_OPTIONS=f"print_stacktrace=1:suppressions={UBSAN_SKIP}")
        self.log = open(self.dir + ".log", "ab")
        self.proc = subprocess.Popen(
            [self.farm.program, "-s", "-d", self.dir, "-h", "0242AC00%04X" % (self.index + 1), "-p", str(4500 + self.index)],
            env=env, pass_fds=[theirs.fileno()], stdin=subprocess.DEVNULL, stdout=self.log, stderr=self.log, cwd=self.farm.dir)
        theirs.close()
        ours.settimeout(REAL_TIMEOUT_S)
        self.sock, self.buf = ours, b""
        self.queue, self.replies = [], []
        self.tx = []  # own transmissions (start, end)
        self.air = []  # frames on their way: [start, end, rssi, queued line, kHz]
        self.busy_until = 0
        self.alive = True
        self.boot_at = self.farm.now
        self.need_boot = True

    @property
    def gpo(self):
        return [bool(self.pins.get(p)) for p in GPO]

    def post(self, t, kind, args=""):
        self.queue.append((t, len(self.queue), f"{kind} {t} {args}\n"))

    # --- what a person or a sensor does to the board ---
    def set_input(self, pin, high):
        self.inputs[pin] = high
        if self.alive:
            self.post(self.farm.now, "I", f"{pin} {int(high)}")

    def din(self, i, active):
        self.set_input(DIN[i], not active)

    def press(self, pin=BTN, ms=200):
        self.set_input(pin, False)
        self.farm.run(ms / 1000)
        self.set_input(pin, True)

    def battery(self, centivolts):
        self.vbat = centivolts
        self.post(self.farm.now, "V", centivolts)

    def http(self, method, url, body=None, wait=30):
        """(status, parsed JSON or raw bytes) of a request to the node's own web server."""
        raw = b"" if body is None else (body if isinstance(body, bytes) else json.dumps(body, ensure_ascii=False).encode())
        self.replies = [r for r in self.replies if r[0] != "h"]
        self.post(self.farm.now, "H", f"{method} {url} {raw.hex() or '-'}")
        _, status, data = self.wait_reply("h", wait)
        try:
            return status, json.loads(data)
        except ValueError:
            return status, data

    def ok(self, method, url, body=None):
        status, data = self.http(method, url, body)
        assert status == 200, f"{self.name} {method} {url} {body}: {status} {data}"
        return data

    def stat(self):
        self.replies = [r for r in self.replies if r[0] != "s"]
        self.post(self.farm.now, "S")
        return self.wait_reply("s", 30)[1]

    def wait_reply(self, kind, wait):
        end = self.farm.now + wait * US
        while self.farm.now < end:
            for r in self.replies:
                if r[0] == kind:
                    self.replies.remove(r)
                    return r
            if not self.alive:
                raise Violation(f"{self.name} went off while answering")
            self.farm.run(0.05)
        raise Violation(f"{self.name} did not answer within {wait} s")

    def power_off(self):
        if self.alive:
            self.proc.send_signal(signal.SIGKILL)
            self.proc.wait()
            self.gone()

    def shut_down(self):
        """End of a scenario: the sanitizer build looks for leaks before it exits."""
        if self.alive and "asan" in self.farm.program:
            self.sock.shutdown(socket.SHUT_RDWR)
            code = self.proc.wait(REAL_TIMEOUT_S)
            self.gone()
            if code:
                raise Violation(f"{self.name} leaked, see {self.dir}.log")
        self.power_off()

    def gone(self):
        self.alive = False
        if self.server:
            self.server.lost()
        self.sock.close()
        self.log.close()
        self.farm.outputs_off(self)

    def power_on(self):
        assert not self.alive
        self.start()

    def cut_after_writes(self, n):
        """Power fails inside the n-th file operation from now."""
        self.post(self.farm.now, "X", n)

    def disk_full(self, full):
        self.post(self.farm.now, "D", int(full))

    def read_log(self):
        with open(self.dir + ".log", errors="replace") as f:
            return f.read()

    # --- socket ---
    def grant(self, horizon):
        lines = []
        if self.need_boot:
            line = self.readline()
            assert line[:1] == "B", line
            at = max(self.boot_at + BOOT_US, self.farm.now)
            lines.append(f"T {at}\n")
            for pin, high in self.inputs.items():
                lines.append(f"I {at} {pin} {int(high)}\n")
            self.need_boot = False
            self.boots += 1
        due = sorted(q for q in self.queue if q[0] <= horizon)
        self.queue = [q for q in self.queue if q[0] > horizon]
        lines += [q[2] for q in due]
        lines.append(f"G {horizon}\n")
        try:
            self.sock.sendall("".join(lines).encode())
        except OSError:
            self.died()

    def readline(self):
        while b"\n" not in self.buf:
            try:
                data = self.sock.recv(1 << 16)
            except socket.timeout:
                raise Violation(f"{self.name} hung: no wait for {REAL_TIMEOUT_S} s of real time") from None
            except OSError:
                data = b""
            if not data:
                return "Z"
            self.buf += data
        line, self.buf = self.buf.split(b"\n", 1)
        return line.decode()

    def died(self):
        code = self.proc.wait()
        self.gone()
        if code:
            tail = "\n".join(self.read_log().splitlines()[-40:])
            raise Violation(f"{self.name} crashed with code {code}\n{tail}")


def airtime_us(size):
    """LONG_FAST: SF11, 250 kHz, 4/5, 16 preamble symbols."""
    symbol = 2**11 / 250_000 * US
    return int((16 + 4.25 + 8 + -(-(8 * size - 44 + 28 + 16) // 44) * 5) * symbol)


class Stranger:
    """A node of somebody else's mesh: only its frames exist."""

    def __init__(self, name):
        self.name, self.tx, self.air = name, [], []


class Farm:
    def __init__(self, directory, seed=1, program=None):
        self.program = program or os.environ["IRRIGATION_SIM_PROGRAM"]
        self.dir = str(directory)
        shutil.rmtree(self.dir, ignore_errors=True)
        os.makedirs(self.dir)
        self.rng = random.Random(seed)
        self.now = 0
        self.nodes = []
        self.loss = 0.0  # probability that a receiver misses a frame
        self.duplicate = 0.0  # probability that a receiver gets a late copy
        self.out_of_range = set()  # {(sender name, receiver name)}
        self.rssi = -70
        self.pumps = {}  # (node name, "gpo"/"valve", index) -> valves that must be able to carry its water
        self.boot_grace_s = 20  # a station closes its valves when it starts, and the gateway hears of it in the heartbeat
        self.dry_since = {}  # pump -> since when it runs against closed valves
        self.longest_dry_s = 0.0
        self.limits = {}  # (node name, "gpo"/"valve", index) -> seconds
        self.frames = 0
        self.strangers = []
        self.stranger_gap_s = 0  # mean time between their frames, 0 = silence
        self.next_stranger = 0
        self.stranger_ids = set()
        self.relayed = {}  # id of a stranger's frame -> names of the nodes that repeated it
        self.step_us = STEP_US
        self.fine_until = 0  # nodes contend for the channel until then
        self.history = []  # (t, node, output, on)

    def add(self, name, **kw):
        n = Node(self, name, len(self.nodes), **kw)
        self.nodes.append(n)
        return n

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        errors = []
        for n in self.nodes:
            try:
                n.shut_down()
            except (Violation, subprocess.TimeoutExpired) as e:
                errors.append(str(e))
                n.power_off()
        if errors:
            raise Violation("; ".join(errors))

    # --- clock ---
    def run(self, seconds):
        end = self.now + int(seconds * US)
        while self.now < end:
            self.step(min(end, self.now + (FINE_US if self.now < self.fine_until else self.step_us)))

    def until(self, cond, timeout, what="condition", poll=0.2):
        end = self.now + int(timeout * US)
        while not cond():
            if self.now >= end:
                raise AssertionError(f"timed out after {timeout} s waiting for {what}")
            self.run(poll)

    def step(self, horizon):
        live = [n for n in self.nodes if n.alive]
        for n in live:
            n.grant(horizon)
        sent = []
        for n in live:
            while n.alive:
                line = n.readline()
                kind = line[0]
                if kind == "E":
                    break
                if kind == "Z":
                    n.died()
                    break
                t, _, rest = line[2:].partition(" ")
                t = int(t)
                if kind == "P":
                    pin, level = rest.split()
                    self.pin(n, t, int(pin), int(level))
                elif kind == "F":
                    khz, air, frame = rest.split()
                    self.note_relay(n, frame)
                    sent.append((t, int(air) * 1000, khz, frame, n))
                elif kind == "h":
                    status, data = rest.split()
                    n.replies.append(("h", int(status), b"" if data == "-" else bytes.fromhex(data)))
                elif kind == "s":
                    n.replies.append(("s", json.loads(rest)))
                elif kind in "NM" and n.server:
                    n.server.heard(kind, t, rest)
                elif kind == "R":
                    if n.server:
                        n.server.lost()
                    self.outputs_off(n)
                    n.boot_at, n.need_boot = t, True
                    n.queue, n.air, n.tx, n.busy_until = [], [], [], 0
                    break
        sent += self.stranger_frames(horizon)
        self.now = horizon
        for s in sorted(sent, key=lambda s: s[0]):
            self.transmit(*s)
        self.check()

    # --- radio ---
    def public_mesh(self, gap_s, nodes=5):
        """Nodes with another key talk on PUBLIC_KHZ, one frame every gap_s on average."""
        self.strangers = self.strangers or [Stranger(f"stranger{i}") for i in range(nodes)]
        self.stranger_gap_s = gap_s
        self.next_stranger = self.now

    def stranger_frames(self, horizon):
        out = []
        while self.stranger_gap_s and self.next_stranger < horizon:
            t = self.next_stranger
            who = self.rng.choice(self.strangers)
            if any(b > t for a, b in who.tx):
                self.next_stranger = t + US
                continue
            self.next_stranger = t + max(1, int(self.rng.expovariate(1 / (self.stranger_gap_s * US))))
            ident = self.rng.randrange(1, 1 << 32)
            self.stranger_ids.add(ident)
            source = 0x5EED0000 + self.strangers.index(who)
            # broadcast, 3 of 3 hops left, channel hash of the public LongFast channel
            header = struct.pack("<IIIBBBB", 0xFFFFFFFF, source, ident, 3 | 3 << 5, 8, 0, source & 0xFF)
            frame = header + self.rng.randbytes(self.rng.randint(20, 120))
            out.append((t, airtime_us(len(frame)), str(PUBLIC_KHZ), frame.hex(), who))
        return out

    def note_relay(self, node, frame):
        ident = struct.unpack_from("<I", bytes.fromhex(frame), 8)[0]
        if ident in self.stranger_ids:
            self.relayed.setdefault(ident, set()).add(node.name)

    def transmit(self, t, air, khz, frame, sender):
        end = t + air
        self.frames += 1
        self.fine_until = max(self.fine_until, end + 2 * US)
        assert end >= self.now, "frame shorter than the simulation step"
        sender.tx = [x for x in sender.tx if x[1] > t - 10 * US] + [(t, end)]
        for a in sender.air:
            if a[0] < end and a[1] > t:
                self.spoil(sender, a)  # half duplex
        for n in self.nodes:
            if n is sender or not n.alive or n.need_boot or (sender.name, n.name) in self.out_of_range:
                continue
            n.post(max(t, self.now), "C", f"{khz} {end}")
            rssi = self.rssi + self.rng.randint(-8, 8)
            got = [t, end, rssi, None, khz]
            n.air = [a for a in n.air if a[1] > t]
            ok = not any(a < end and b > t for a, b in n.tx)
            for other in n.air:
                if other[4] != khz:
                    continue
                if other[2] < rssi + 6:
                    self.spoil(n, other)
                if rssi < other[2] + 6:
                    ok = False
            if ok and self.rng.random() >= self.loss:
                got[3] = f"F {end} {khz} 6.0 {rssi} {frame}\n"
                n.queue.append((end, len(n.queue), got[3]))
                if self.rng.random() < self.duplicate:
                    late = end + self.rng.randint(US, 20 * US)
                    n.post(late, "F", f"{khz} 6.0 {rssi} {frame}")
            n.air.append(got)

    @staticmethod
    def spoil(node, frame):
        node.queue = [q for q in node.queue if q[2] is not frame[3]]

    # --- hydraulics, from the pins alone ---
    def pin(self, n, t, pin, level):
        before = n.pins.get(pin, 0)
        n.pins[pin] = level
        if before == level:
            return
        for i, (a, b) in enumerate(VALVES):
            if pin not in (a, b):
                continue
            if level:
                n.pin_since[pin] = t
                if n.pins.get(b if pin == a else a):
                    raise Violation(f"{n.name} valve {i}: both coils energized")
            else:
                width = (t - n.pin_since.pop(pin, t)) / 1000
                if width > MAX_PULSE_MS:
                    raise Violation(f"{n.name} valve {i}: {width:.0f} ms pulse")
                if width >= 20 and n.valve_open[i] != (pin == a):
                    n.valve_open[i], n.valve_since[i] = pin == a, t
                    self.history.append((t, n.name, f"valve{i}", pin == a))
        if pin == LED and level:
            n.led_on.append(t)
        if pin in GPO:
            n.pin_since[pin] = t
            self.history.append((t, n.name, f"gpo{GPO.index(pin)}", bool(level)))

    def outputs_off(self, n):
        for i, on in enumerate(n.gpo):
            if on:
                self.history.append((self.now, n.name, f"gpo{i}", False))
        n.reset_outputs()

    @staticmethod
    def led_verdict(n, since):
        """What the status LED answered to a button after time `since`: bursts of 2 flashes = OK, 3 = FAIL."""
        bursts, last = [], None  # [start, flashes]
        for t in n.led_on:
            if t < since:
                continue
            if last is not None and t - last < 0.27 * US:
                bursts[-1][1] += 1
            else:
                bursts.append([t, 1])
            last = t
        # The answers repeat about every second; the idle patterns, with as many flashes, every five
        sizes = {a[1] for a, b in zip(bursts, bursts[1:]) if a[1] == b[1] and b[0] - a[0] < 1.6 * US}
        return "FAIL" if 3 in sizes else "OK" if 2 in sizes else None

    def is_on(self, out):
        name, kind, i = out
        n = next(n for n in self.nodes if n.name == name)
        return n.gpo[i] if kind == "gpo" else n.valve_open[i]

    def check(self):
        for n in self.nodes:
            if not n.alive:
                continue
            for pin, since in n.pin_since.items():
                if pin in GPO:
                    if n.pins.get(pin):
                        self.check_time(n, "gpo", GPO.index(pin), since)
                elif self.now - since > (MAX_PULSE_MS + STEP_US / 1000) * 1000:
                    raise Violation(f"{n.name} pin {pin}: coil left energized")
            for i in (0, 1):
                if n.valve_open[i]:
                    self.check_time(n, "valve", i, max(n.valve_since[i], n.boot_at))
        for pump, valves in self.pumps.items():
            if not self.is_on(pump) or any(self.is_on(v) for v in valves):
                self.dry_since.pop(pump, None)
                continue
            dry = (self.now - self.dry_since.setdefault(pump, self.now)) / US
            self.longest_dry_s = max(self.longest_dry_s, dry)
            stations = [n for n in self.nodes if n.name in {v[0] for v in valves}]
            if all(self.now - n.boot_at > (self.boot_grace_s + 5) * US for n in stations) or dry > self.boot_grace_s:
                raise Violation(f"t={self.now / US:.1f}s: pump {pump} on with every valve closed; "
                                f"last switches {[(round(t / US, 1), *h) for t, *h in self.history[-6:]]}")

    def check_time(self, n, kind, i, since):
        limit = self.limits.get((n.name, kind, i), HARD_LIMIT_S)
        if self.now - since > limit * US:
            raise Violation(f"{n.name} {kind}{i} on for more than {limit} s")

    # --- setup steps shared by the scenarios ---
    def provision(self, node, role, farm_name=""):
        boots = node.boots
        node.ok("POST", "/api/node/provision", {"role": role, "farmName": farm_name})
        self.until(lambda: node.boots > boots, 30, f"{node.name} to reboot")
        self.run(5)
        node.num = node.stat()["node"]

    def pair(self, gateway, station, timeout=180):
        gateway.ok("POST", "/api/gateway/command", {"kind": "approve_pairing"})
        station.press()
        self.until(lambda: self.bound(station) == gateway.num, timeout, f"{station.name} to pair", poll=2)
        self.run(20)

    def bound(self, station):
        if not station.alive or station.need_boot:
            return 0
        return station.ok("GET", "/api/node/node")["boundGateway"]

    def zone(self, gateway, zid, node, index=0, tipo=0, max_min=30):
        gateway.ok("POST", "/api/gateway/zones", {"id": zid, "name": f"Z{zid}", "node": node.num, "tipo": tipo,
                                                  "index": index, "maxMin": max_min, "padraoMin": min(10, max_min)})


def build_farm(directory, stations=1, seed=1, farm_name="", **kw):
    farm = Farm(directory, seed)
    try:
        gw = farm.add("gw", **kw)
        farm.run(8)
        farm.provision(gw, GATEWAY, farm_name)
        for i in range(stations):
            st = farm.add(f"st{i + 1}", **kw)
            farm.run(8)
            farm.provision(st, ESTACAO)
            farm.pair(gw, st)
    except BaseException:
        farm.__exit__()
        raise
    return farm
