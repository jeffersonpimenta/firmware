"""The simulated gateway commands a real board over a real radio.

On the PC with the HackRF and the board (env irrigation_s3_station):   python air_bridge.py --port COM11
In the simulator container:                                            python3 board_station.py [scenario ...] [--hours H]

The gateway is the firmware itself, in real time. Its frames go out through the HackRF; the frames of the board come back by
USB, copied as they leave its radio. The checks of farm.py (pulses, dry pump, time limits) run on the pins of the board.
"""
import argparse
import os
import re
import socket
import sys
import time

from board_soak import MEMORY, TROUBLE
from farm import BTN, DIN, ESTACAO, GATEWAY, US, Farm, Violation, airtime_us

PINS = {1: 16, 2: 17, 3: 4, 4: 13, 5: 2, 6: 12, 48: 25}  # outputs of the board -> of the simulated board
INPUTS = {BTN: 21, DIN[0]: 44, DIN[1]: 43}
FREE = 2  # the zone without a pump: valve 1
GROUP = {"id": 0, "nome": "Bancada", "bombaZoneId": 3, "zonas": [1], "minOpen": 1, "maxOpen": 1, "transicao": 0,
         "overlapS": 5, "startAfterOpenS": 5, "stopBeforeCloseS": 5, "minRunMin": 0, "maxStartsHour": 0}


class Board:
    """Stands in farm.nodes like a simulated node."""

    def __init__(self, farm, name, link):
        self.farm, self.name, self.link = farm, name, link
        self.alive, self.need_boot = True, False
        self.num = self.boots = self.boot_at = self.busy_until = 0
        self.valve_open, self.valve_since = [False, False], [0, 0]
        self.pins, self.pin_since, self.led_on = {}, {}, []
        self.queue, self.air, self.tx, self.lines, self.frames = [], [], [], [], []
        self.offset, self.last_ms = None, 0  # farm time of the board's millis() 0
        self.memory, self.trouble = [], []
        self.buf = b""

    gpo = property(lambda self: [bool(self.pins.get(p)) for p in (2, 12)])

    def tell(self, text):
        self.link.sendall(f"B {text}\n".encode())

    def set_input(self, pin, high):
        self.tell(f"I {INPUTS[pin]} {int(high)}")

    def press(self, pin=BTN, ms=250):
        self.set_input(pin, False)
        self.farm.run(ms / 1000)
        self.set_input(pin, True)

    def post(self, *args):
        pass

    def shut_down(self):
        self.alive = False

    power_off = shut_down

    def reset_outputs(self):
        self.pins, self.pin_since = {}, {}

    def at(self, ms):
        if self.offset is None or ms < self.last_ms:  # its clock went back: it restarted
            self.offset = self.farm.now - ms * 1000
        self.last_ms = ms
        return self.offset + ms * 1000

    def grant(self, horizon):
        self.link.setblocking(False)
        try:
            while True:
                data = self.link.recv(1 << 16)
                if not data:
                    raise Violation("the air bridge is gone")
                self.buf += data
        except BlockingIOError:
            pass
        self.link.setblocking(True)
        *lines, self.buf = self.buf.split(b"\n")
        for line in lines:
            self.take(line.decode(errors="replace"))
        self.lines.append("E")

    def take(self, line):
        w = line.split()
        if line.startswith("BENCH PIN") and len(w) == 5:
            ms, pin, level = map(int, w[2:])
            if pin in PINS:
                self.lines.append(f"P {self.at(ms)} {PINS[pin]} {level}")
        elif line.startswith("BENCH FRAME") and len(w) == 3:
            self.frames.append((self.farm.now, bytes.fromhex(w[2])))
            self.lines.append(f"F {self.farm.now} {self.farm.khz} {airtime_us(len(w[2]) // 2) // 1000} {w[2]}")
        elif line.startswith("BENCH BOOT") and len(w) == 4:
            self.at(int(w[2]))
            self.num, self.boot_at = int(w[3]), self.farm.now
            self.boots += 1
        elif MEMORY.search(line):
            self.memory.append((self.farm.now // US, *map(int, MEMORY.search(line).groups())))
        elif TROUBLE.search(line) and "rst:0x" not in line:
            self.trouble.append(line)
            print("!!", line, flush=True)
        elif line.startswith("S "):
            self.farm.on_air -= 1

    def readline(self):
        return self.lines.pop(0)

    def restart(self):
        boots = self.boots
        self.tell("R")
        self.farm.outputs_off(self)  # it says so itself only seconds later, when it is up again
        self.farm.until(lambda: self.boots > boots, 60, "the board to restart")


class AirFarm(Farm):
    """Runs at the pace of the wall clock and hands what the gateway says to the HackRF."""

    def __init__(self, directory, link, **kw):
        super().__init__(directory, **kw)
        self.khz = 919_875
        self.link = link
        self.zero = time.monotonic()
        self.on_air = self.sent = 0
        self.silent = False  # the gateway is not heard any more
        self.lose = 0.0  # frames of the gateway that never leave
        self.copies = 1
        self.corrupt = False
        self.recorded, self.dropped = [], []

    def step(self, horizon):
        super().step(horizon)
        ahead = self.now / US - (time.monotonic() - self.zero)
        if ahead > 0:
            time.sleep(ahead)
        elif ahead < -5:  # the PC was busy: do not run to catch up, the board would see a hurried gateway
            self.zero = time.monotonic() - self.now / US

    def say(self, data):
        self.link.sendall(f"F {data.hex()}\n".encode())
        self.on_air += 1
        self.sent += 1

    def transmit(self, t, air, khz, frame, sender):
        super().transmit(max(t, self.now - air + 1), air, khz, frame, sender)
        if sender is self.board or self.silent and sender is self.nodes[0]:
            return
        data = bytes.fromhex(frame)
        if sender is self.nodes[0]:
            self.recorded.append(data)
            if self.rng.random() < self.lose:
                self.dropped.append(self.now)
                return
            if self.corrupt:  # the CRC of the radio is right, the content is not
                i = self.rng.randrange(16, len(data))
                data = data[:i] + bytes([data[i] ^ 1 << self.rng.randrange(8)]) + data[i + 1:]
        elif self.on_air > 1:
            return  # one HackRF: the gateway comes first
        for _ in range(self.copies):
            self.say(data)


def expect(ok, what):
    if not ok:
        raise Violation(what)


def command(farm, kind, zone=0, duration=0):
    return farm.nodes[0].http("POST", "/api/gateway/command", {"kind": kind, "zoneId": zone, "durationS": duration})


def group(farm, action, duration=0):
    return farm.nodes[0].http("POST", "/api/gateway/groups/command", {"id": 1, "acao": action, "durationS": duration})


def quiet(farm):
    """Everything closed, the radio as it should be."""
    farm.silent, farm.lose, farm.copies, farm.corrupt, farm.stranger_gap_s = False, 0.0, 1, False, 0
    group(farm, "fechar")
    command(farm, "close_all")
    farm.until(lambda: not any(farm.board.valve_open) and not any(farm.board.gpo), 180, "the board to close")
    farm.run(15)


def delays(farm, count, what):
    """Seconds from the click to the move of the valve."""
    board, took = farm.board, []
    for i in range(count):
        for kind, state in (("open", True), ("close", False)):
            start = farm.now
            expect(command(farm, kind, FREE, 600)[0] == 200, f"{kind} refused")
            farm.until(lambda s=state: board.valve_open[1] is s, 90, f"the valve to {kind}")
            took.append((farm.now - start) / US)
            farm.run(farm.rng.uniform(4, 9))
    took.sort()
    print(f"   {what}: {len(took)} commands, typical {took[len(took) // 2]:.1f} s, worst {took[-1]:.1f} s", flush=True)
    return took


def open_and_close(farm):
    delays(farm, 10, "clear channel")


def foreign_traffic(farm):
    for gap in (10, 4):
        farm.public_mesh(gap)
        delays(farm, 6, f"a foreign frame every {gap} s")
    print(f"   foreign frames {len(farm.stranger_ids)}, repeated by the board "
          f"{sum('board' in names for names in farm.relayed.values())}")


def pump_cycle(farm):
    board = farm.board
    expect(group(farm, "abrir", 60)[0] == 200, "group refused")
    farm.until(lambda: board.gpo[0], 120, "the pump to start")
    expect(any(board.valve_open), "pump before the valve")
    farm.until(lambda: not board.gpo[0], 200, "the pump to stop")
    farm.until(lambda: not any(board.valve_open), 120, "the valves to close")


def lost_frames(farm):
    """The gateway tries three times. When none arrives it has to raise the alert, and a new click has to work.

    More is lost than farm.lose: the HackRF does not listen before it talks and collides with nodes that repeat a frame."""
    board, gw, took, given_up = farm.board, farm.nodes[0], [], 0
    farm.lose = 0.3
    for _ in range(6):
        for kind, state in (("open", True), ("close", False)):
            for click in range(4):
                start = farm.now
                expect(command(farm, kind, FREE, 600)[0] == 200, f"{kind} refused")
                try:
                    farm.until(lambda s=state: board.valve_open[1] is s, 45, f"the valve to {kind}")
                    took.append((farm.now - start) / US)
                    break
                except AssertionError:
                    expect(gw.ok("GET", "/api/gateway/overview")["alertCount"], f"{kind} given up without an alert")
                    given_up += 1
            expect(board.valve_open[1] is state, f"{kind} did not work in four clicks")
            farm.run(farm.rng.uniform(4, 9))
    took.sort()
    print(f"   30% of the gateway's frames lost: {len(took)} commands, typical {took[len(took) // 2]:.1f} s, worst {took[-1]:.1f} s, "
          f"{len(farm.dropped)} frames lost, {given_up} given up with an alert", flush=True)


def repeated_frames(farm):
    """Every frame arrives twice, then old ones are played again."""
    board, farm.copies = farm.board, 2
    delays(farm, 3, "every frame twice")
    farm.copies = 1
    farm.recorded.clear()
    command(farm, "open", FREE, 600)
    farm.until(lambda: board.valve_open[1], 60, "the valve to open")
    old = list(farm.recorded)
    command(farm, "close", FREE)
    farm.until(lambda: not board.valve_open[1], 60, "the valve to close")
    farm.run(10)
    boots = board.boots
    for again in range(2):  # the second time the board has restarted and forgotten which packets it has seen
        for data in old:
            farm.say(data)
        end = farm.now + 40 * US
        while farm.now < end:
            farm.run(1)
            expect(not board.valve_open[1], "an old recording opened the valve" + (" after a restart" if again else ""))
        if not again:
            board.restart()
            farm.run(45)
    expect(board.boots == boots + 1, "the board restarted on its own")


def corrupted_frames(farm):
    """Frames that do not decrypt to what the gateway wrote do nothing and break nothing."""
    board, farm.corrupt = farm.board, True
    boots = board.boots
    for _ in range(5):
        command(farm, "open", FREE, 600)
        farm.run(12)
    for _ in range(25):
        farm.say(farm.rng.randbytes(farm.rng.randint(1, 200)))
    farm.run(60)
    expect(board.boots == boots, "the board restarted")
    farm.corrupt = False
    farm.run(5)
    delays(farm, 2, "after 25 random frames")


def gateway_gone(farm):
    """The board closes by its own timer, pump included."""
    board = farm.board
    farm.limits[("board", "valve", 1)] = 65
    expect(command(farm, "open", FREE, 60)[0] == 200, "open refused")
    farm.until(lambda: board.valve_open[1], 60, "the valve to open")
    farm.silent = True
    farm.until(lambda: not board.valve_open[1], 75, "the timer of the board")
    farm.limits.clear()
    farm.silent = False
    farm.run(30)
    expect(group(farm, "abrir", 120)[0] == 200, "group refused")
    farm.until(lambda: board.gpo[0], 120, "the pump to start")
    farm.silent = True
    farm.until(lambda: not board.gpo[0], 400, "the pump to stop without the gateway")
    farm.until(lambda: not any(board.valve_open), 400, "the valves to close without the gateway")


def power_cut(farm):
    """The board restarts while it waters: pump off, valves closed, and back to work."""
    board = farm.board
    expect(group(farm, "abrir", 600)[0] == 200, "group refused")
    farm.until(lambda: board.gpo[0], 120, "the pump to start")
    board.restart()
    expect(not board.gpo[0], "the pump survived the restart")
    farm.run(60)
    quiet(farm)
    delays(farm, 2, "after the restart")


def button(farm):
    """The input of the board asks the gateway, over the air, for a zone."""
    board = farm.board
    farm.nodes[0].ok("POST", "/api/gateway/acionamento/entrada",
                     {"node": board.num, "i": 0, "mode": 3, "invertido": True, "targetZoneId": FREE})
    farm.run(120)
    for state in (True, False):
        start = farm.now
        board.press(DIN[0])
        farm.until(lambda s=state: board.valve_open[1] is s, 60, f"the button to {'open' if state else 'close'}")
        print(f"   button to valve: {(farm.now - start) / US:.1f} s", flush=True)
        farm.run(12)
        expect(farm.led_verdict(board, start) == "OK", "the LED of the button did not say OK")


def burst(farm, count):
    """Opens and closes a valve every few seconds. Returns the delays and how many clicks the board did not obey."""
    board, took, missed = farm.board, [], 0
    for _ in range(count):
        for kind, state in (("open", True), ("close", False)):
            start = farm.now
            expect(command(farm, kind, FREE, 600)[0] == 200, f"{kind} refused")
            try:
                farm.until(lambda s=state: board.valve_open[1] is s, 45, f"the valve to {kind}")
                took.append((farm.now - start) / US)
            except AssertionError:  # the three tries were lost in collisions
                missed += 1
            farm.run(farm.rng.uniform(3, 6))
    return took, missed


def long_run(farm, hours, intense=False):
    """Pump cycles, commands and foreign traffic, watching the internal RAM."""
    board, end, n = farm.board, farm.now + int(hours * 3600 * US), 0
    took, missed = [], 0
    farm.public_mesh(8 if intense else 20)
    farm.run(120)
    first = len(board.memory)
    while farm.now < end:
        pump_cycle(farm)
        if intense:
            more, lost = burst(farm, 10)
            took, missed = took + more, missed + lost
        else:
            command(farm, "open", FREE, 60)
            farm.run(farm.rng.uniform(60, 90))
        n += 1
        if n % 5 == 0:
            print(f"   {n} cycles, {len(took)} commands obeyed, {missed} lost, RAM {board.memory[-1] if board.memory else '-'}", flush=True)
    if took:
        took.sort()
        print(f"   {len(took)} commands obeyed, {missed} lost; typical {took[len(took) // 2]:.1f} s, worst {took[-1]:.1f} s")
        expect(missed <= 0.05 * (len(took) + missed), "too many commands lost")
    m = board.memory[first:]
    expect(len(m) >= 6, "too short to judge the memory")
    third = max(1, len(m) // 3)
    early, late = min(x[1] for x in m[third:2 * third]), min(x[1] for x in m[2 * third:])
    print(f"   {n} pump cycles; internal RAM free {late} B, worst {min(x[2] for x in m)} B, largest block "
          f"{min(x[3] for x in m)} B, loop stack free {min(x[4] for x in m)} B, change {late - early} B")
    expect(early - late <= 2048, "free RAM keeps going down")


def removed(farm):
    """Taken out of the farm, the board erases itself."""
    board, boots = farm.board, farm.board.boots
    farm.nodes[0].ok("POST", "/api/gateway/groups/delete", {"id": 1})
    for zone in (1, 2, 3):
        farm.nodes[0].ok("POST", "/api/gateway/zones/delete", {"id": zone})
    farm.nodes[0].ok("POST", "/api/gateway/stations/delete", {"node": board.num})
    farm.until(lambda: board.boots > boots, 180, "the board to erase itself")
    farm.run(20)


SCENARIOS = [open_and_close, pump_cycle, button, lost_frames, repeated_frames, corrupted_frames, foreign_traffic, gateway_gone,
             power_cut]


def prepare(farm):
    gw = farm.add("gw")
    board = farm.board = Board(farm, "board", farm.link)
    farm.nodes.append(board)
    farm.out_of_range.add(("gw", "board"))  # farm.py must not deliver it: the HackRF does
    farm.run(8)
    farm.provision(gw, GATEWAY)
    farm.zero = time.monotonic() - farm.now / US
    boots = board.boots
    board.tell("F")
    farm.until(lambda: board.boots > boots, 60, "the board to erase itself")
    farm.run(8)
    boots = board.boots
    board.tell(f"P {ESTACAO}")
    farm.until(lambda: board.boots > boots, 60, "the board to become a station")
    farm.run(10)
    start = farm.now
    gw.ok("POST", "/api/gateway/command", {"kind": "approve_pairing"})
    board.press()
    farm.until(lambda: any(s.get("node", s.get("id")) == board.num for s in gw.ok("GET", "/api/gateway/stations")), 180,
               "the board to pair", poll=2)
    print(f"paired over the air in {(farm.now - start) / US:.0f} s, board {board.num:#010x}", flush=True)
    farm.run(20)
    farm.zone(gw, 1, board, 0)
    farm.zone(gw, 2, board, 1)
    farm.zone(gw, 3, board, 0, tipo=1, max_min=60)
    gw.ok("POST", "/api/gateway/groups", GROUP)
    farm.run(120)
    farm.pumps[("board", "gpo", 0)] = [("board", "valve", 0)]


def main():
    args = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    args.add_argument("only", nargs="*", help=", ".join(s.__name__ for s in SCENARIOS + [removed]))
    args.add_argument("--bridge", default="host.docker.internal:4700")
    args.add_argument("--hours", type=float, default=0, help="of the long run after the scenarios")
    args.add_argument("--intense", action="store_true", help="long run with a command every few seconds")
    args.add_argument("--out", default="/tmp/board-station")
    args = args.parse_args()
    host, port = args.bridge.rsplit(":", 1)
    link = socket.create_connection((host, int(port)), 10)
    link.settimeout(None)
    failed = []
    with AirFarm(os.path.join(args.out, "farm"), link) as farm:
        prepare(farm)
        todo = [s for s in SCENARIOS if not args.only or s.__name__ in args.only]
        if args.hours:
            todo.append(lambda f: long_run(f, args.hours, args.intense))
        for scenario in todo + ([removed] if not args.only or "removed" in args.only else []):
            name = re.sub(r"\W", "", scenario.__name__.replace("lambda", "long_run"))
            began = time.time()
            try:
                scenario(farm)
                if scenario is not removed:
                    quiet(farm)
                result = "PASS"
            except (AssertionError, Violation) as e:
                failed.append(name)
                result = f"FAIL {e}"
                if scenario is not removed:
                    try:
                        quiet(farm)
                    except (AssertionError, Violation) as again:
                        result += f"; then {again}"
            print(f"{name}: {result} ({time.time() - began:.0f} s)", flush=True)
        trouble = farm.board.trouble
        print(f"{farm.sent} frames sent by the HackRF, {len(farm.board.frames)} by the board, "
              f"longest dry pump {farm.longest_dry_s:.1f} s, board problems: {trouble[:5]}")
    print("PASS" if not failed and not trouble else f"FAIL {failed}")
    sys.exit(bool(failed or trouble))


if __name__ == "__main__":
    main()
