"""Bad radio, power cuts, bursts and hostile requests. farm.check() watches the safety rules at every step."""
import json
import os
import random

import pytest
from farm import DIN, STEP_US, US
from test_smoke import GROUP, command, gw_of, pump_farm, sensor_interlock

pytestmark = pytest.mark.stress


def settle_closed(farm, stations, timeout):
    """After everything calms down, all outputs must be off."""
    farm.loss = farm.duplicate = 0.0
    farm.out_of_range.clear()
    on = lambda: [s.name for s in stations if any(s.valve_open) or any(s.gpo)]
    try:
        farm.until(lambda: not on(), timeout, "every output to turn off", poll=5)
    except AssertionError as e:
        raise AssertionError(f"{e}: still on at {on()}") from None


@pytest.mark.parametrize("seed", [1, 2, 3])
def test_pump_group_over_a_bad_radio(make_farm, seed):
    farm, gw, st, pump = pump_farm(make_farm)
    farm.rng = random.Random(seed)
    farm.loss, farm.duplicate = 0.35, 0.2
    for _ in range(4):
        gw.ok("POST", "/api/gateway/groups/command", {"id": 1, "acao": "abrir", "durationS": 180})
        farm.run(farm.rng.randint(5, 150))
        gw.ok("POST", "/api/gateway/groups/command", {"id": 1, "acao": "fechar"})
        farm.run(farm.rng.randint(5, 60))
    settle_closed(farm, farm.nodes, 900)


@pytest.mark.parametrize("victim", ["gw", "st1"])
def test_power_cuts_during_a_pump_cycle(make_farm, victim):
    farm, gw, st, pump = pump_farm(make_farm)
    node = gw if victim == "gw" else st
    for delay in (1, 6, 12, 25, 45):
        gw.http("POST", "/api/gateway/groups/command", {"id": 1, "acao": "abrir", "durationS": 120})
        farm.run(delay)
        node.power_off()
        farm.run(3)
        node.power_on()
        farm.run(45)
        assert node.http("GET", "/api/node/node")[1]["provisioned"] is True
    settle_closed(farm, farm.nodes, 600)
    print(f"longest pump run against closed valves: {farm.longest_dry_s:.1f} s")


def test_pump_stops_when_the_valve_station_goes_silent(make_farm):
    farm, gw, st, pump = pump_farm(make_farm)
    gw.ok("POST", "/api/gateway/groups/command", {"id": 1, "acao": "abrir", "durationS": 300})
    farm.until(lambda: gw.gpo[0], 120, "the pump to start")
    farm.out_of_range |= {("st1", "gw"), ("gw", "st1")}
    settle = farm.now + 400 * US
    farm.until(lambda: not gw.gpo[0], 400, "the pump to stop", poll=1)
    assert farm.now <= settle


@pytest.mark.parametrize("node_name", ["gw", "st1"])
def test_power_cut_inside_a_file_write(make_farm, node_name):
    """Whatever write the cut hits, the node comes back paired and with its tables."""
    farm = make_farm(1)
    gw, st = farm.nodes
    node = gw if node_name == "gw" else st
    farm.zone(gw, 1, st)
    farm.run(30)
    cuts = 0
    for n in range(1, 13):
        node.cut_after_writes(n)
        farm.run(1)
        if node is gw:
            node.post(farm.now, "H", "POST /api/gateway/zones " + json.dumps(
                {"id": 2, "name": f"C{n}", "node": st.num, "tipo": 0, "index": 1, "maxMin": 30, "padraoMin": 5}).encode().hex())
        else:
            node.post(farm.now, "H", "POST /api/node/node/restore " + json.dumps({"hbMinutes": 10 + n}).encode().hex())
        farm.run(4)
        cuts += not node.alive
        node.power_off()  # when it did not get to the n-th write
        node.power_on()
        farm.run(15)
        state = node.ok("GET", "/api/node/node")
        assert state["provisioned"] and not state["safeMode"], f"cut at write {n}: {state}"
        if node is gw:
            assert 1 in [z["id"] for z in gw.ok("GET", "/api/gateway/zones")], f"cut at write {n} lost the zones"
        else:
            assert state["boundGateway"] == gw.num, f"cut at write {n} lost the pairing"
    assert cuts >= 2, "the request does not write enough for this test to mean anything"
    command(farm, "open", 1, 60)
    farm.until(lambda: st.valve_open[0], 60, "the farm to work after the cuts")


def test_full_flash_keeps_the_farm_working(make_farm):
    """Nothing can be saved: valves still obey, what was saved before survives a power cycle, and saving resumes later."""
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    farm.run(30)
    for node in (gw, st):
        node.disk_full(True)
    farm.run(1)
    zone = {"id": 2, "name": "Nova", "node": st.num, "tipo": 0, "index": 1, "maxMin": 30, "padraoMin": 5}
    print("zone with a full flash:", gw.http("POST", "/api/gateway/zones", zone))
    print("station config with a full flash:", st.http("POST", "/api/node/node/restore", {"hbMinutes": 17}))
    farm.run(3)
    assert 12 in [a["type"] for a in gw.ok("GET", "/api/gateway/alerts")], "the panel does not say that nothing was saved"
    for want in (True, False) * 3:
        command(farm, "open" if want else "close", 1, 300)
        farm.until(lambda: st.valve_open[0] == want, 60, "the valve to obey with a full flash")
        farm.run(20)
    for node in (gw, st):
        node.power_off()
        node.power_on()
    farm.run(20)
    assert 1 in [z["id"] for z in gw.ok("GET", "/api/gateway/zones")], "the full flash lost the zones"
    state = st.ok("GET", "/api/node/node")
    assert state["provisioned"] and state["boundGateway"] == gw.num, f"the full flash lost the pairing: {state}"
    gw.ok("POST", "/api/gateway/zones", zone)  # the new processes have room again
    farm.run(10)
    gw.power_off()
    gw.power_on()
    farm.run(15)
    assert 2 in [z["id"] for z in gw.ok("GET", "/api/gateway/zones")], "saving did not resume"
    command(farm, "open", 1, 60)
    farm.until(lambda: st.valve_open[0], 60, "the farm to work afterwards")


def test_new_rule_reaches_a_station_that_missed_it(make_farm):
    """The config with the rule is lost on the air. Long before the next heartbeat (10 min) it must be sent again."""
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    sensor_interlock(farm, gw, st, [1], action=1)
    epoch = st.ok("GET", "/api/node/node")["configEpoch"]
    farm.out_of_range.add(("gw", "st1"))
    gw.ok("POST", "/api/gateway/interlocks", {
        "id": 1, "tipo": 0, "node": st.num, "sensor": 0, "condicao": 0, "valor": 0, "histerese": 0, "acao": 0,
        "todas": False, "maxAbertas": 0, "mensagem": "seco", "zonas": [1]})
    farm.run(20)
    farm.out_of_range.clear()
    farm.until(lambda: st.ok("GET", "/api/node/node")["configEpoch"] > epoch, 90, "the rule to be sent again", poll=2)


def test_burst_of_commands_and_buttons(make_farm):
    farm = make_farm(2)
    gw, a, b = farm.nodes
    for zid, (node, index) in enumerate([(a, 0), (a, 1), (b, 0), (b, 1)], 1):
        farm.zone(gw, zid, node, index)
    gw.ok("POST", "/api/gateway/acionamento/entrada", {"node": a.num, "i": 0, "mode": 3, "invertido": True, "targetZoneId": 3})
    farm.run(60)
    rng = farm.rng
    for _ in range(150):
        gw.post(farm.now, "H", "POST /api/gateway/command " + json.dumps(
            {"kind": rng.choice(["open", "open", "close", "pulse"]), "zoneId": rng.randint(1, 4), "durationS": 60}).encode().hex())
        if rng.random() < 0.3:
            a.din(0, rng.random() < 0.5)
        farm.run(rng.random())
    a.din(0, False)
    farm.run(30)
    settle_closed(farm, farm.nodes, 800)  # the button opens its zone for ten minutes
    farm.run(120)  # the per-minute command limit of the stations expires
    command(farm, "open", 1, 60)
    farm.until(lambda: a.valve_open[0], 40, "a normal command after the burst")


def test_hostile_requests_do_not_crash(make_farm):
    farm = make_farm(1)
    gw, st = farm.nodes
    routes = []
    here = os.path.join("/src", "src", "modules", "irrigation")
    for name in ("IrrigationWebEndpoints.cpp", "IrrigationPortalEndpoints.cpp", "ServicePortalEndpoints.cpp"):
        with open(os.path.join(here, name), encoding="utf-8") as f:
            text = f.read()
        parts = text.split('"/api/')[1:]
        for p in parts:
            url = "/api/" + p.split('"', 1)[0]
            if '"GET"' in p[:120]:
                routes.append(("GET", url))
            elif '"POST"' in p[:120]:
                routes.append(("POST", url))
    routes = sorted({r for r in routes if not any(w in r[1] for w in ("reset", "reboot", "provision", "stations/delete"))})
    assert len(routes) > 50
    bodies = [b"", b"{", b"[]", b'{"id":-1}', b'{"id":99999999999999999999,"zonas":[', b'{"name":"' + b"\xc3" * 300 + b'"}',
              b'{"steps":[{"zoneId":1' + b"," * 2000, b"\x00" * 100, b"9" * 5000, json.dumps(GROUP).encode()]
    for node in (gw, st):
        for method, url in routes:
            for body in [None] if method == "GET" else bodies:
                status, _ = node.http(method, url, body)
                assert status in (200, 202, 400, 401, 403, 404, 409, 413, 500, 503), (url, body, status)
    farm.run(30)


@pytest.mark.parametrize("count", [8, 16])
def test_full_farm_of_stations(make_farm, count):
    farm = make_farm(count, seed=5)
    gw, stations = farm.nodes[0], farm.nodes[1:]
    for i, st in enumerate(stations):
        farm.zone(gw, i + 1, st)
    farm.run(60)
    farm.loss = 0.1
    for i in range(len(stations)):
        assert command(farm, "open", i + 1, 600)[0] == 200
        farm.run(8)
    farm.until(lambda: all(s.valve_open[0] for s in stations), 120, "every valve to open", poll=2)
    command(farm, "close_all")
    settle_closed(farm, stations, 300)


def test_clock_wrap(make_farm):
    """millis() passes 2^32 (49.7 days) in the middle of a cycle."""
    farm = make_farm(1, millis=2**32 - 420_000)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    farm.limits[("st1", "valve", 0)] = 62
    wrapped = False
    for _ in range(12):
        command(farm, "open", 1, 60)
        farm.until(lambda: st.valve_open[0], 30, "the valve to open")
        farm.until(lambda: not st.valve_open[0], 70, "the timer to close it")
        farm.run(5)
        wrapped = st.stat()["millis"] < 2**31 and gw.stat()["millis"] < 2**31
        if wrapped:
            break
    assert wrapped
    command(farm, "open", 1, 60)
    farm.until(lambda: st.valve_open[0], 30, "the valve to open after the wrap")


def test_low_battery_refuses_to_open(make_farm):
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    st.battery(900)
    farm.run(30)
    command(farm, "open", 1, 60)
    farm.run(30)
    assert not st.valve_open[0]


def test_unpaired_station_cannot_command(make_farm):
    """A second farm with the same factory key must not move this one."""
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    other = farm.add("gw2")
    farm.run(8)
    farm.provision(other, 1)
    farm.zone(other, 1, st)
    other.http("POST", "/api/gateway/command", {"kind": "open", "zoneId": 1, "durationS": 60})
    farm.run(60)
    assert not st.valve_open[0], "a foreign gateway opened the valve"


@pytest.mark.parametrize("gap_s", [0, 10, 4, 2])
def test_command_delay_on_a_busy_public_channel(make_farm, gap_s):
    """Measures how long a valve takes to obey while strangers fill the channel. gap_s 0 is a silent channel."""
    farm = make_farm(1, seed=7)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    farm.public_mesh(gap_s)
    farm.run(120)
    delays, failed = [], 0
    for i in range(20):
        want = i % 2 == 0
        start = farm.now
        assert command(farm, "open" if want else "close", 1, 600)[0] == 200
        try:
            farm.until(lambda: st.valve_open[0] == want, 60, "the valve")
            delays.append((farm.now - start) / US)
        except AssertionError:
            failed += 1
        farm.run(20)
    delays.sort()
    print(f"public frame every {gap_s} s: median {delays[len(delays) // 2]:.1f} s, worst {delays[-1]:.1f} s, "
          f"{failed} of 20 not done in 60 s")
    if gap_s != 2:
        assert failed == 0
    settle_closed(farm, [st], 700)


def test_pump_group_on_a_busy_public_channel(make_farm):
    farm, gw, st, pump = pump_farm(make_farm)
    farm.public_mesh(gap_s=4)
    for _ in range(4):
        gw.http("POST", "/api/gateway/groups/command", {"id": 1, "acao": "abrir", "durationS": 180})
        farm.run(120)
        gw.http("POST", "/api/gateway/groups/command", {"id": 1, "acao": "fechar"})
        farm.run(60)
    assert any(n == pump.name and out == "gpo0" and on for _, n, out, on in farm.history), "the pump never ran"
    settle_closed(farm, farm.nodes, 900)


def test_recorded_command_is_void_after_a_restart(make_farm):
    """Frames taped off the air and played again must not open a valve, not even once the station has restarted."""
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    farm.run(30)
    taped, transmit = [], farm.transmit

    def tape(t, air, khz, frame, sender):
        if sender is gw:
            taped.append((khz, frame))
        transmit(t, air, khz, frame, sender)

    farm.transmit = tape
    command(farm, "open", 1, 600)
    farm.until(lambda: st.valve_open[0], 30, "the valve to open")
    farm.transmit = transmit
    command(farm, "close", 1)
    farm.until(lambda: not st.valve_open[0], 30, "the valve to close")
    farm.run(5)
    st.power_off()
    st.power_on()
    farm.run(30)
    for khz, frame in taped:
        st.post(farm.now, "F", f"{khz} 6.0 -70 {frame}")
        farm.run(5)
        assert not st.valve_open[0], "an old recording opened the valve"
    assert command(farm, "open", 1, 60)[0] == 200
    farm.until(lambda: st.valve_open[0], 30, "a new command to work")


def test_close_all_reaches_a_valve_the_gateway_believes_closed(make_farm):
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    farm.run(30)
    farm.out_of_range = {("st1", "gw")}  # the gateway does not hear that the valve opened
    st.ok("POST", "/api/node/node/pulse", {"valveId": 0, "durationS": 600})
    farm.until(lambda: st.valve_open[0], 30, "the local test to open the valve")
    farm.run(5)
    assert command(farm, "close_all")[0] == 200
    farm.until(lambda: not st.valve_open[0], 40, "close all")
