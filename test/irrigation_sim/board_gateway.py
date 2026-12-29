"""A simulated station pairs with a real gateway over a real radio and obeys it.

The other way round of board_station.py, with the same firmware on the board (env irrigation_s3_station) and the same
air_bridge.py on the PC. The panel of the board is used over Wi-Fi, so the board has to be set up first:

    python3 board_gateway.py --setup           erases the board and makes it a gateway; then join it to the Wi-Fi by its portal
    python3 board_gateway.py --panel 192.168.2.117
    python3 board_gateway.py --panel 192.168.2.117 --by-hand pairing commands     a person approves on the panel
    python3 board_gateway.py --dry             the same scenarios with a simulated gateway and no radio
"""
import argparse
import json
import os
import socket
import sys
import time
import urllib.error
import urllib.request

from board_station import AirFarm, Board
from farm import ESTACAO, GATEWAY, US, Farm, Violation


CMD_FAIL = 8  # AlertType, StationMonitor.h


class Gateway(Board):
    panel = ""

    def http(self, method, url, body=None, wait=20):
        data = None if body is None else json.dumps(body).encode()
        request = urllib.request.Request(f"http://{self.panel}{url}", data, {"Content-Type": "application/json"}, method=method)
        for again in range(3):
            try:
                with urllib.request.urlopen(request, timeout=wait) as r:
                    raw, status = r.read(), r.status
                break
            except urllib.error.HTTPError as e:
                raw, status = e.read(), e.code
                break
            except OSError:
                if again == 2 or method != "GET":
                    raise
                self.farm.run(2)
        try:
            return status, json.loads(raw)
        except ValueError:
            return status, raw

    def ok(self, method, url, body=None):
        status, data = self.http(method, url, body)
        assert status == 200, f"panel {method} {url} {body}: {status} {data}"
        return data


def expect(ok, what):
    if not ok:
        raise Violation(what)


def deaf(farm, on):
    """The answers of the station stop reaching the gateway."""
    farm.silent = on
    if farm.dry:
        (farm.out_of_range.add if on else farm.out_of_range.discard)(("st1", "gw"))


def zone(farm):
    return next(z for z in farm.gw.ok("GET", "/api/gateway/zones") if z["id"] == 1)


def alerts(farm):
    """How many commands failed. Other alerts, such as the adopted configuration of a new station, are only printed."""
    listed = farm.gw.ok("GET", "/api/gateway/alerts")
    others = {(a["type"], a["arg"]) for a in listed if a["type"] != CMD_FAIL}
    if others - farm.noted:
        print(f"   other alerts (type, arg): {sorted(others - farm.noted)}", flush=True)
        farm.noted |= others
    return sum(a["type"] == CMD_FAIL for a in listed)


def move(farm, kind, wait=90):
    """From the click on the panel to the valve, and to the panel knowing it."""
    start, want = farm.now, kind == "open"
    status, data = farm.gw.http("POST", "/api/gateway/command", {"kind": kind, "zoneId": 1, "durationS": 600})
    expect(status == 200, f"{kind} refused: {data}")
    farm.until(lambda: farm.st.valve_open[0] is want, wait, f"the valve to {kind}")
    valve = (farm.now - start) / US
    farm.until(lambda: zone(farm)["aberta"] is want, wait, f"the panel to show {kind}", poll=0.5)
    print(f"   {kind}: valve {valve:.1f} s, panel {(farm.now - start) / US:.1f} s", flush=True)
    farm.run(6)


def not_approved(farm):
    """Nobody approves: the gateway hears the request and lets nobody in."""
    farm.st.press()
    farm.until(lambda: farm.gw.ok("GET", "/api/gateway/overview")["pairingPending"], 60, "the request to show on the panel", poll=1)
    farm.run(40)
    expect(farm.bound(farm.st) == 0, "the station paired without an approval")
    expect(farm.st.num not in [s["node"] for s in farm.gw.ok("GET", "/api/gateway/stations")], "the gateway lists a station nobody approved")
    farm.run(130)  # both windows close


def pairing(farm):
    start = farm.now
    farm.st.press()
    farm.until(lambda: farm.gw.ok("GET", "/api/gateway/overview")["pairingPending"], 60, "the request to show on the panel", poll=1)
    print(f"   request on the panel after {(farm.now - start) / US:.1f} s", flush=True)
    if farm.by_hand:
        print("   WAITING for the approval on the panel", flush=True)
        for _ in range(15):  # the request expires: the station asks again, as its owner would
            try:
                farm.until(lambda: farm.bound(farm.st) == farm.gw.num, 125, "the approval", poll=1)
                break
            except (AssertionError, Violation):
                farm.st.press()
    else:
        farm.gw.ok("POST", "/api/gateway/command", {"kind": "approve_pairing"})
    farm.until(lambda: farm.bound(farm.st) == farm.gw.num, 120, "the station to pair", poll=1)
    print(f"   paired after {(farm.now - start) / US:.1f} s", flush=True)
    farm.run(60)
    expect(farm.st.num in [s["node"] for s in farm.gw.ok("GET", "/api/gateway/stations")], "the panel does not list the station")
    farm.gw.ok("POST", "/api/gateway/zones", {"id": 1, "name": "Radio", "node": farm.st.num, "tipo": 0, "index": 0,
                                              "maxMin": 30, "padraoMin": 10})
    farm.run(30)


def commands(farm):
    before = alerts(farm)
    for _ in range(4):
        move(farm, "open")
        move(farm, "close")
    expect(alerts(farm) == before, "an alert although every command was answered")


def answers_twice(farm):
    before, farm.copies = alerts(farm), 2
    move(farm, "open")
    move(farm, "close")
    expect(alerts(farm) == before, "a repeated answer raised an alert")


def refused_by_station(farm):
    """Battery too low: the station says no and the panel says so."""
    before, full = alerts(farm), farm.st.vbat
    farm.st.battery(1000)
    farm.run(5)
    farm.gw.http("POST", "/api/gateway/command", {"kind": "open", "zoneId": 1, "durationS": 600})
    farm.until(lambda: alerts(farm) > before, 90, "the refusal to show on the panel", poll=1)
    expect(not farm.st.valve_open[0] and not zone(farm)["aberta"], "the panel shows a refused valve as open")
    farm.st.battery(full)
    farm.run(20)


def lost_answers(farm):
    """The valve obeys, the answer never arrives: the panel has to raise the alert."""
    before = alerts(farm)
    deaf(farm, True)
    farm.gw.ok("POST", "/api/gateway/command", {"kind": "open", "zoneId": 1, "durationS": 600})
    farm.until(lambda: farm.st.valve_open[0], 60, "the valve to open")
    farm.until(lambda: alerts(farm) > before, 120, "the alert of an unanswered command", poll=1)
    deaf(farm, False)
    farm.run(5)
    move(farm, "close")


def station_restarts(farm):
    """Off and on again, the station is still in the farm."""
    farm.st.power_off()
    farm.run(20)
    farm.st.power_on()
    farm.run(40)
    move(farm, "open")
    move(farm, "close")


def history(farm):
    """The event log of the panel has the pairing, the commands and both kinds of failure."""
    farm.run(5)
    rows = {(r["acao"], r["resultado"]) for r in farm.gw.ok("GET", "/api/gateway/audit?fmt=json&n=500") if r["node"] == farm.st.num}
    missing = {"pairing": (5, 0), "open": (0, 0), "close": (1, 0), "refused": (0, 1), "unanswered": (0, 2)}
    missing = [name for name, row in missing.items() if row not in rows]
    expect(not missing, f"not in the event log: {missing}")


SCENARIOS = [not_approved, pairing, commands, answers_twice, refused_by_station, lost_answers, station_restarts, history]


def setup(farm):
    board = farm.gw
    for order in ("F", f"P {GATEWAY}"):
        boots = board.boots
        board.tell(order)
        farm.until(lambda: board.boots > boots, 60, "the board to restart")
        farm.run(8)
    print(f"the board is a gateway, {board.num:#010x}: join it to the Wi-Fi")


def main():
    args = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    args.add_argument("only", nargs="*", help=", ".join(s.__name__ for s in SCENARIOS))
    args.add_argument("--setup", action="store_true")
    args.add_argument("--dry", action="store_true")
    args.add_argument("--stay", type=float, default=0, metavar="MINUTES", help="then leave the station on the air for a person to use")
    args.add_argument("--by-hand", action="store_true", help="wait for a person to approve the pairing on the panel")
    args.add_argument("--panel", default="")
    args.add_argument("--bridge", default="host.docker.internal:4700")
    args.add_argument("--out", default="/tmp/board-gateway")
    args = args.parse_args()
    where, failed = os.path.join(args.out, "farm"), []
    if args.dry:
        farm = Farm(where, 1)
    else:
        host, port = args.bridge.rsplit(":", 1)
        link = socket.create_connection((host, int(port)), 10)
        link.settimeout(None)
        farm = AirFarm(where, link)
    farm.dry, farm.silent, farm.copies, farm.by_hand = args.dry, False, 1, args.by_hand
    farm.noted = set()
    with farm:
        if args.setup:
            farm.gw = farm.board = Gateway(farm, "board", link)
            farm.nodes.append(farm.gw)
            return setup(farm)
        st = farm.st = farm.add("st1")  # first: the HackRF speaks for nodes[0]
        if args.dry:
            farm.gw = farm.add("gw")
            farm.run(8)
            farm.provision(farm.gw, GATEWAY)
        else:
            farm.gw = farm.board = Gateway(farm, "board", link)
            farm.gw.panel = args.panel
            farm.nodes.append(farm.gw)
            farm.out_of_range.add(("st1", "board"))  # farm.py must not deliver it: the HackRF does
            farm.gw.num = farm.gw.ok("GET", "/api/gateway/overview")["selfNode"]
            farm.run(8)
        farm.provision(st, ESTACAO)
        farm.run(10)
        if not args.dry:
            farm.zero = time.monotonic() - farm.now / US
        for scenario in SCENARIOS:
            if args.only and scenario.__name__ not in args.only:
                continue
            began = farm.now
            try:
                scenario(farm)
                result = "PASS"
            except (AssertionError, Violation, OSError) as e:
                failed.append(scenario.__name__)
                result = f"FAIL {e}"
            deaf(farm, False)
            farm.copies = 1
            print(f"{scenario.__name__}: {result} ({(farm.now - began) / US:.0f} s)", flush=True)
            if failed and scenario is pairing:
                break
        if args.stay and not failed:
            print(f"the station stays on the air for {args.stay:g} minutes", flush=True)
            seen, end = None, farm.now + args.stay * 60 * US
            while farm.now < end:
                farm.run(1)
                state = {f"valve {i + 1}": v for i, v in enumerate(farm.st.valve_open)}
                state |= {f"relay {i + 1}": v for i, v in enumerate(farm.st.gpo)}
                if state != seen:
                    print(f"   {time.strftime('%H:%M:%S')} on: {[k for k, on in state.items() if on]}", flush=True)
                    seen = state
        trouble = [] if args.dry else farm.gw.trouble
    print("PASS" if not failed and not trouble else f"FAIL {failed} {trouble[:5]}")
    sys.exit(bool(failed or trouble))


if __name__ == "__main__":
    main()
