"""Happy path of every feature, checked at the pins of the boards."""
import glob
import json

import pytest
from board_soak import round_of_use, setup
from farm import DIN, EPOCH0, ESTACAO, SENSOR, US
from remote import LOGIN, connect

pytestmark = pytest.mark.smoke

GROUP = {"id": 0, "nome": "Talhao", "bombaZoneId": 3, "zonas": [1, 2], "minOpen": 1, "maxOpen": 2, "transicao": 0,
         "overlapS": 5, "startAfterOpenS": 5, "stopBeforeCloseS": 5, "minRunMin": 0, "maxStartsHour": 8}


def gw_of(farm):
    return farm.nodes[0]


def command(farm, kind, zone=0, duration=0):
    return gw_of(farm).http("POST", "/api/gateway/command", {"kind": kind, "zoneId": zone, "durationS": duration})


def pump_farm(make_farm, pump_on_gateway=True, settle=120):
    """Two valves on a station, the pump on a relay of the gateway or of the same station."""
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st, 0)
    farm.zone(gw, 2, st, 1)
    pump = gw if pump_on_gateway else st
    farm.zone(gw, 3, pump, 0, tipo=1, max_min=60)
    gw.ok("POST", "/api/gateway/groups", GROUP)
    farm.run(settle)  # the station learns that its relay is a group pump
    farm.pumps[(pump.name, "gpo", 0)] = [(st.name, "valve", 0), (st.name, "valve", 1)]
    return farm, gw, st, pump


def test_station_pairs_with_a_named_farm(make_farm):
    """The name typed in the wizard is a label for the panel and must not move the gateway to another channel."""
    farm = make_farm(1, farm_name="Fazenda São João")
    gw = gw_of(farm)
    assert gw.ok("GET", "/api/gateway/overview")["farmName"] == "Fazenda São João"
    gw.power_off()
    gw.power_on()
    farm.run(10)
    assert gw.ok("GET", "/api/gateway/overview")["farmName"] == "Fazenda São João"


def test_board_is_offered_only_after_its_approval(make_farm):
    """Whoever only asks to pair, or was removed, is in no list the screens use to pick an input or a sensor."""
    farm = make_farm(0)
    gw = farm.nodes[0]
    st = farm.add("st1")
    farm.run(8)
    farm.provision(st, ESTACAO)

    def listed():
        sensors, inputs = gw.ok("GET", "/api/gateway/sensors"), gw.ok("GET", "/api/gateway/acionamento")["nodes"]
        return st.num in [s["node"] for s in sensors], st.num in [n["node"] for n in inputs]

    st.press()
    farm.until(lambda: gw.ok("GET", "/api/gateway/overview")["pairingPending"], 60, "the request to show")
    farm.run(150)  # long enough for the station to report
    assert listed() == (False, False)
    asked = (0, 18, 0, 0, st.num)
    assert history(gw).count(asked) == 1, history(gw)  # the station repeats its call every 10 s: one request, one line
    farm.pair(gw, st)
    farm.until(lambda: listed() == (True, True), 60, "the approved station to be offered")
    gw.ok("POST", "/api/gateway/stations/delete", {"node": st.num})
    farm.run(10)
    assert listed() == (False, False)


def test_open_and_close_zone(make_farm):
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    assert command(farm, "open", 1, 120)[0] == 200
    farm.until(lambda: st.valve_open[0], 30, "the valve to open")
    farm.run(20)
    assert gw.ok("GET", "/api/gateway/zones")[0]["aberta"] is True
    assert command(farm, "close", 1)[0] == 200
    farm.until(lambda: not st.valve_open[0], 30, "the valve to close")
    farm.run(20)
    assert gw.ok("GET", "/api/gateway/zones")[0]["aberta"] is False


def test_altered_command_does_nothing(make_farm):
    """Someone with a radio and no key records a command, raises its sequence number and sends it.

    The channel cipher lets a flipped bit through. A station that took it opened the valve, stored the high number and
    refused every real command from then on, also after a restart."""
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    farm.run(60)  # the station has its configuration
    transmit, altered = farm.transmit, []

    def alter(t, air, khz, frame, sender):
        data = bytearray.fromhex(frame)
        if sender is gw and data[:4] == st.num.to_bytes(4, "little"):
            data[16 + 5 + 4 + 2] ^= 0x10  # radio header, start of Data, version/type/flags, third byte of the number
            altered.append(t)
        transmit(t, air, khz, data.hex(), sender)

    farm.transmit = alter
    command(farm, "open", 1, 600)
    end = farm.now + 40 * US
    while farm.now < end:
        farm.run(1)
        assert not st.valve_open[0], "the altered command opened the valve"
    assert altered
    farm.transmit = transmit
    st.power_off()
    st.power_on()
    farm.run(20)
    command(farm, "open", 1, 600)
    farm.until(lambda: st.valve_open[0], 40, "the real command to open the valve")
    command(farm, "close", 1)
    farm.until(lambda: not st.valve_open[0], 40, "the real command to close the valve")


def test_zone_closes_by_its_own_timer(make_farm):
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    farm.limits[("st1", "valve", 0)] = 62
    command(farm, "open", 1, 60)
    farm.until(lambda: st.valve_open[0], 30, "the valve to open")
    gw.power_off()  # the gateway is not needed for it
    farm.until(lambda: not st.valve_open[0], 70, "the timer")


def test_program_runs_its_steps(make_farm):
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st, 0)
    farm.zone(gw, 2, st, 1)
    gw.ok("POST", "/api/gateway/timezone", {"tz": "<-03>3"})
    minute = (gw.ok("GET", "/api/gateway/time")["nowEpoch"] // 60 - 180) % 1440
    gw.ok("POST", "/api/gateway/programs", {"id": 1, "daysMask": 127, "startMinute": (minute + 2) % 1440, "enabled": True,
                                           "steps": [{"zoneId": 1, "durationMin": 1}, {"zoneId": 2, "durationMin": 1}]})
    farm.until(lambda: st.valve_open[0], 200, "step 1")
    farm.until(lambda: st.valve_open[1], 100, "step 2")
    farm.until(lambda: not any(st.valve_open), 100, "the end")


def test_backup_of_a_full_table_of_programs(make_farm):
    """16 programs of 8 steps and 24 zones: more than the 8 KB a backup could have before."""
    farm = make_farm(1)
    gw, st = farm.nodes
    for i in range(1, 25):
        gw.ok("POST", "/api/gateway/zones", {"id": i, "name": f"Zona longa {i:03}", "node": st.num, "tipo": 0, "index": i % 2,
                                            "maxMin": 120, "padraoMin": 20})
    program = {"daysMask": 127, "startMinute": 1439, "enabled": False,
               "steps": [{"zoneId": 17 + i, "durationMin": 120} for i in range(8)]}
    for i in range(1, 17):
        gw.ok("POST", "/api/gateway/programs", {"id": i, **program})
    assert gw.http("POST", "/api/gateway/programs", {"id": 17, **program})[0] == 400
    before = gw.ok("GET", "/api/gateway/programs")
    assert len(before) == 16
    backup = gw.ok("GET", "/api/gateway/export")
    print("full backup:", len(json.dumps(backup, separators=(",", ":"))), "bytes")
    for p in before[4:]:
        gw.ok("POST", "/api/gateway/programs/delete", {"id": p["id"]})
    gw.ok("POST", "/api/gateway/import", backup)
    farm.run(5)
    gw.power_off()
    gw.power_on()
    farm.run(20)
    assert gw.ok("GET", "/api/gateway/programs") == before


@pytest.mark.parametrize("pump_on_gateway", [True, False])
def test_group_with_pump(make_farm, pump_on_gateway):
    farm, gw, st, pump = pump_farm(make_farm, pump_on_gateway)
    gw.ok("POST", "/api/gateway/groups/command", {"id": 1, "acao": "abrir", "durationS": 120})
    farm.until(lambda: pump.gpo[0], 120, "the pump to start")
    assert any(st.valve_open)
    farm.run(3)
    left = [z["restanteS"] for z in gw.ok("GET", "/api/gateway/zones") if z["aberta"]]
    assert left and all(60 <= s <= 120 for s in left), left  # what was asked, not the timers of the outputs
    farm.until(lambda: not pump.gpo[0], 400, "the pump to stop")
    farm.until(lambda: not any(st.valve_open), 120, "the valves to close")


def know_the_boards(farm, gw):
    """Until a station sends its configuration the gateway accepts any output for it, and refuses to set its inputs."""
    farm.until(lambda: all(s["outputs"] for s in gw.ok("GET", "/api/gateway/stations")), 120, "the outputs of the stations", poll=2)


def test_input_of_a_station_drives_a_zone_of_another(make_farm):
    farm = make_farm(2)
    gw, a, b = farm.nodes
    know_the_boards(farm, gw)
    farm.zone(gw, 1, b)
    gw.ok("POST", "/api/gateway/acionamento/entrada", {"node": a.num, "i": 0, "mode": 3, "invertido": True, "targetZoneId": 1})
    farm.run(120)
    at = farm.now
    a.press(DIN[0])
    farm.until(lambda: b.valve_open[0], 40, "the button to open")
    farm.run(10)
    assert farm.led_verdict(a, at) == "OK"
    a.press(DIN[0])
    farm.until(lambda: not b.valve_open[0], 40, "the button to close")


def sensor_interlock(farm, gw, st, zones, action):
    """The first sensor input of the station, a contact to ground, blocks the zones while active."""
    st.set_input(SENSOR[0], True)
    st.ok("POST", "/api/node/node/restore", {"sensores": [{"idx": 0, "tipo": 0, "pino": SENSOR[0], "flags": 1}]})
    farm.run(30)
    gw.ok("POST", "/api/gateway/interlocks", {"id": 1, "tipo": 0, "node": st.num, "sensor": 0, "condicao": 0, "valor": 0,
                                             "histerese": 0, "acao": action, "todas": False, "maxAbertas": 0,
                                             "mensagem": "seco", "zonas": zones})
    farm.run(90)


@pytest.mark.parametrize("since_sync_s", [0, 12, 40])
def test_sensor_interlock_closes_and_blocks(make_farm, since_sync_s):
    """The station's own new config must reach the gateway even right after another exchange (30 s pause between them)."""
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    farm.run(since_sync_s)
    sensor_interlock(farm, gw, st, [1], action=1)
    assert command(farm, "open", 1, 600)[0] == 200
    farm.until(lambda: st.valve_open[0], 30, "the valve to open")
    st.set_input(SENSOR[0], False)
    farm.until(lambda: not st.valve_open[0], 60, "the interlock to close the valve")
    farm.run(30)
    status, _ = command(farm, "open", 1, 600)
    farm.run(30)
    assert not st.valve_open[0]
    assert status != 200, "the panel says a blocked command was accepted"
    st.set_input(SENSOR[0], True)
    farm.run(60)
    assert command(farm, "open", 1, 600)[0] == 200
    farm.until(lambda: st.valve_open[0], 30, "the valve to open once the sensor is back")


def test_zone_on_an_output_the_board_lacks_is_refused(make_farm):
    farm = make_farm(1)
    gw, st = farm.nodes
    know_the_boards(farm, gw)
    for node in (gw, st):
        zone = {"id": 5, "name": "Teste", "node": node.num, "tipo": 0, "index": 7, "maxMin": 30, "padraoMin": 15}
        status, body = gw.http("POST", "/api/gateway/zones", zone)
        assert status != 200, node.name
        assert "válvula 8" in str(body)
    assert gw.ok("GET", "/api/gateway/zones") == []
    # What the zone form offers: 2 valves, 2 relays, 4 inputs and 2 sensors on both boards
    two_each = [{"tipo": t, "index": i} for t in (0, 1) for i in (0, 1)]
    for board in (gw.ok("GET", "/api/gateway/overview")["self"], gw.ok("GET", "/api/gateway/stations")[0]):
        assert (board["outputs"], board["inputMask"], board["sensorMask"]) == (two_each, 15, 3)


def test_local_valve_that_cannot_open_is_refused_at_once(make_farm):
    """A zone kept by an older firmware on an output the board no longer has."""
    farm = make_farm(0)
    gw = farm.nodes[0]
    farm.zone(gw, 1, gw, 1)
    gw.ok("POST", "/api/node/node/restore", {"numValves": 1})
    farm.run(30)
    assert command(farm, "open", 1, 600)[0] != 200, "the panel says a refused command was accepted"
    farm.run(30)
    assert gw.ok("GET", "/api/gateway/overview")["alertCount"] == 0


def test_gateway_lists_and_obeys_its_own_sensor(make_farm):
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    sensor_interlock(farm, gw, gw, [1], action=1)
    gw.ok("POST", "/api/gateway/sensors/name", {"node": gw.num, "sensor": 0, "nome": "Boia"})
    own = [s for s in gw.ok("GET", "/api/gateway/sensors") if s["node"] == gw.num]
    assert [(i["idx"], i["tipo"], i["nome"]) for i in own[0]["sensores"]] == [(0, 0, "Boia")]
    idle = own[0]["sensores"][0]["valor"]
    assert command(farm, "open", 1, 600)[0] == 200
    farm.until(lambda: st.valve_open[0], 30, "the valve to open")
    gw.set_input(SENSOR[0], False)
    farm.until(lambda: not st.valve_open[0], 60, "the gateway's own sensor to close the valve")
    own = [s for s in gw.ok("GET", "/api/gateway/sensors") if s["node"] == gw.num]
    assert own[0]["sensores"][0]["valor"] != idle


def test_button_does_not_say_ok_while_the_pump_is_blocked(make_farm):
    farm, gw, st, pump = pump_farm(make_farm)
    sensor_interlock(farm, gw, st, [3], action=1)
    gw.ok("POST", "/api/gateway/acionamento/entrada", {"node": st.num, "i": 0, "mode": 3, "invertido": True, "targetZoneId": 1})
    farm.run(120)
    st.set_input(SENSOR[0], False)
    farm.run(60)
    seen, at = len(farm.history), farm.now
    st.press(DIN[0])
    farm.run(30)
    assert not any(st.valve_open) and not gw.gpo[0]
    assert not [h for h in farm.history[seen:] if h[3]], "something opened"
    assert "FAIL" == farm.led_verdict(st, at)


def simultaneity(gw, zones, limit):
    gw.ok("POST", "/api/gateway/interlocks", {"id": 2, "tipo": 1, "node": 0, "sensor": 0, "condicao": 0, "valor": 0,
                                             "histerese": 0, "acao": 0, "todas": False, "maxAbertas": limit,
                                             "mensagem": "vazao", "zonas": zones})


def test_simultaneity_limit_refuses_the_second_zone(make_farm):
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st, 0)
    farm.zone(gw, 2, st, 1)
    simultaneity(gw, [1, 2], 1)
    command(farm, "open", 1, 300)
    farm.until(lambda: st.valve_open[0], 30, "zone 1")
    farm.run(20)
    status, _ = command(farm, "open", 2, 300)
    farm.run(30)
    assert not st.valve_open[1]
    assert status != 200, "the panel says a refused command was accepted"


def test_new_config_does_not_interrupt_a_zone(make_farm):
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    farm.run(60)
    command(farm, "open", 1, 600)
    farm.until(lambda: st.valve_open[0], 30, "the valve to open")
    seen = len(farm.history)
    gw.ok("POST", "/api/gateway/acionamento/entrada", {"node": st.num, "i": 0, "mode": 3, "invertido": True, "targetZoneId": 1})
    farm.until(lambda: "config applied" in st.read_log(), 120, "the station to get the new config", poll=5)
    farm.run(10)
    assert st.valve_open[0] and len(farm.history) == seen


def test_contact_closed_at_power_up_is_not_a_press(make_farm):
    """Also when the panel changes the polarity of an input."""
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    farm.run(30)
    for inverted in (True, False):
        gw.ok("POST", "/api/gateway/acionamento/entrada",
              {"node": st.num, "i": 0, "mode": 3, "invertido": inverted, "targetZoneId": 1})
        farm.run(60)
        assert not st.valve_open[0], "changing the input opened the valve"
    st.power_off()
    farm.run(2)
    st.power_on()
    farm.run(40)
    assert not st.valve_open[0], "power coming back opened the valve"


def test_group_created_right_before_use(make_farm):
    """The station gets its new config around the first cycle; the pump must still see an open valve."""
    farm, gw, st, pump = pump_farm(make_farm, settle=2)
    gw.ok("POST", "/api/gateway/groups/command", {"id": 1, "acao": "abrir", "durationS": 120})
    farm.until(lambda: pump.gpo[0], 120, "the pump to start")
    farm.until(lambda: not any(st.valve_open), 500, "the cycle to end")


def test_station_portal_cannot_start_a_group_pump(make_farm):
    farm, gw, st, pump = pump_farm(make_farm, pump_on_gateway=False)
    status, _ = st.http("POST", "/api/node/gpo", {"gpo": 0, "action": 1, "durationS": 60, "confirm": True})
    farm.run(10)
    assert status != 200
    assert not st.gpo[0]


def test_gateway_reset_closes_the_farm_first(make_farm):
    farm, gw, st, pump = pump_farm(make_farm)
    gw.ok("POST", "/api/gateway/groups/command", {"id": 1, "acao": "abrir", "durationS": 1200})
    farm.until(lambda: gw.gpo[0], 120, "the pump to start")
    boots = gw.boots
    gw.http("POST", "/api/node/node/reset", {})
    farm.until(lambda: gw.boots > boots, 200, "the reset")
    assert not any(st.valve_open), "the gateway forgot the farm with a valve open"


def test_removed_station_forgets_the_farm(make_farm):
    farm = make_farm(2)
    gw, a, b = farm.nodes
    farm.zone(gw, 1, b)
    boots = a.boots
    gw.ok("POST", "/api/gateway/stations/delete", {"node": a.num})
    farm.until(lambda: a.boots > boots, 120, "the removed station to erase itself")
    farm.run(10)
    assert farm.bound(a) == 0
    command(farm, "open", 1, 60)
    farm.until(lambda: b.valve_open[0], 30, "the other station to keep working")


def test_configuration_survives_a_power_cycle(make_farm):
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    farm.run(30)
    for n in farm.nodes:
        n.power_off()
    farm.run(5)
    for n in farm.nodes:
        n.power_on()
    farm.run(60)
    assert command(farm, "open", 1, 60)[0] == 200
    farm.until(lambda: st.valve_open[0], 60, "the valve to open after the power cycle")


def test_farm_shares_the_air_with_the_public_mesh(make_farm):
    """Frames of strangers, with a key the farm lacks, are repeated, and the pump group works among them."""
    farm, gw, st, pump = pump_farm(make_farm)
    farm.public_mesh(gap_s=15)
    farm.run(120)
    gw.ok("POST", "/api/gateway/groups/command", {"id": 1, "acao": "abrir", "durationS": 120})
    farm.until(lambda: pump.gpo[0], 120, "the pump to start")
    gw.ok("POST", "/api/gateway/groups/command", {"id": 1, "acao": "fechar"})
    farm.until(lambda: not pump.gpo[0] and not any(st.valve_open), 180, "the group to close")
    farm.run(60)
    print(f"{len(farm.relayed)} of {len(farm.stranger_ids)} public frames repeated")
    assert len(farm.relayed) > len(farm.stranger_ids) / 2


def test_station_from_an_older_firmware_moves_to_the_public_frequency(make_farm):
    """Older firmware saved no slot (0): after the update the station must be on the frequency of the others."""
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    farm.run(10)
    st.power_off()
    (path,) = glob.glob(st.dir + "/**/config.proto", recursive=True)
    with open(path, "rb") as f:
        saved = f.read()
    assert saved.count(b"\x58\x14") == 1  # LoRaConfig.channel_num = 20
    with open(path, "wb") as f:
        f.write(saved.replace(b"\x58\x14", b"\x58\x00"))
    st.power_on()
    farm.run(20)
    command(farm, "open", 1, 60)
    farm.until(lambda: st.valve_open[0], 30, "the valve to open")


def test_load_of_the_board_soak(make_farm):
    """board_soak.py sends the same requests to a real board, where a wrong one would waste hours."""
    farm = make_farm(0)
    gw = gw_of(farm)
    setup(gw.http, gw.ok("GET", "/api/gateway/overview")["selfNode"])
    bad = []
    for n in range(30):
        bad += round_of_use(gw.http, n)
        farm.run(20)
    assert not bad
    assert any(out == "gpo0" and on for _, _, out, on in farm.history), "the pump never ran"


def test_refused_and_unanswered_are_two_alerts(make_farm):
    """Refused for low battery (reason 1), then zone 1 without an answer: the second alert used to vanish into the first."""
    farm = make_farm()
    gw, st = farm.nodes[:2]
    farm.zone(gw, 1, st, 0)
    farm.run(60)
    st.battery(1000)
    farm.run(5)
    gw.http("POST", "/api/gateway/command", {"kind": "open", "zoneId": 1, "durationS": 600})
    farm.run(20)
    assert not st.valve_open[0]
    st.battery(1280)
    farm.run(20)
    farm.out_of_range.add(("st1", "gw"))
    gw.ok("POST", "/api/gateway/command", {"kind": "open", "zoneId": 1, "durationS": 600})
    farm.run(60)
    args = {a["arg"] for a in gw.ok("GET", "/api/gateway/alerts") if a["type"] == 8}
    assert args == {1 | 1 << 8, 1}, args


def test_a_board_in_use_does_not_change_role(make_farm):
    """A page that lost its style sheet showed the first-boot role buttons on a paired station."""
    farm = make_farm()
    gw, st = farm.nodes[:2]
    before = st.ok("GET", "/api/node/node")
    boots = st.boots
    assert st.http("POST", "/api/node/provision", {"role": 1, "farmName": "x"})[0] == 400
    farm.run(30)
    after = st.ok("GET", "/api/node/node")
    assert (st.boots, after["role"], after["boundGateway"]) == (boots, before["role"], gw.num)
    assert 0 <= after["gwHeardS"] < 3600, after


def history(gw):
    """(origin, action, target, result, node) of the event log, oldest first."""
    rows = gw.ok("GET", "/api/gateway/audit?fmt=json&n=500")
    return [(r["origem"], r["acao"], r["alvo"], r["resultado"], r["node"]) for r in reversed(rows)]


def test_event_log_tells_what_was_sent_to_a_station(make_farm):
    """Only the outputs of the gateway itself used to be logged: a farm with every valve on stations had an empty log."""
    farm = make_farm()
    gw, st = farm.nodes[:2]
    panel, opened, closed, pulse, paired = 2, 0, 1, 2, 5
    assert (panel, paired, 0, 0, st.num) in history(gw)
    farm.zone(gw, 1, st, 0)
    farm.run(60)
    before = len(history(gw))
    command = lambda kind: gw.ok("POST", "/api/gateway/command", {"kind": kind, "zoneId": 1, "durationS": 600})
    command("open")
    farm.run(15)
    command("close")
    farm.run(15)
    gw.ok("POST", "/api/gateway/stations/pulse", {"node": st.num, "tipo": 0, "index": 1, "durationS": 5})
    farm.run(20)
    st.battery(1000)
    farm.run(5)
    command("open")
    farm.run(20)
    st.battery(1280)
    farm.run(20)
    farm.out_of_range.add(("st1", "gw"))
    command("open")
    farm.run(60)
    assert history(gw)[before:] == [
        (panel, opened, 1, 0, st.num), (panel, closed, 1, 0, st.num), (panel, pulse, 1, 0, st.num),
        (panel, opened, 1, 0, st.num), (panel, opened, 1, 1, st.num),  # sent, refused
        (panel, opened, 1, 0, st.num), (panel, opened, 1, 2, st.num)]  # sent, no answer


def test_lost_question_about_the_new_station_is_repeated(make_farm):
    """The gateway asks right after the pairing, while the station restarts: unrepeated, its board stayed unknown until the
    next heartbeat."""
    farm = make_farm()
    gw = farm.nodes[0]
    farm.out_of_range.add(("gw", "st1"))
    farm.run(20)
    farm.out_of_range.clear()
    know_the_boards(farm, gw)


def test_close_all_reaches_a_valve_whose_answers_were_lost(make_farm):
    """The valve opened, no answer came back, and the last report the gateway has is from before: it is not closed."""
    farm = make_farm()
    gw, st = farm.nodes[:2]
    know_the_boards(farm, gw)
    farm.zone(gw, 1, st, 0)
    farm.run(60)
    farm.out_of_range.add(("st1", "gw"))
    assert command(farm, "open", 1, 600)[0] == 200
    farm.until(lambda: st.valve_open[0], 40, "the valve to open")
    farm.run(60)
    farm.out_of_range.clear()
    command(farm, "close_all")
    farm.until(lambda: not st.valve_open[0], 60, "close all to close it")


@pytest.mark.parametrize("where", ["gateway", "station"])
def test_input_that_follows_a_level(make_farm, where):
    """Open while the level lasts, past the default time of the zone, with one line in the event log for each change."""
    farm = make_farm()
    gw, st = farm.nodes[:2]
    know_the_boards(farm, gw)
    node = gw if where == "gateway" else st
    gw.ok("POST", "/api/gateway/zones", {"id": 1, "name": "Z1", "node": st.num, "tipo": 0, "index": 0, "maxMin": 30, "padraoMin": 2})
    farm.run(60)
    node.set_input(DIN[0], True)
    gw.ok("POST", "/api/gateway/acionamento/entrada", {"node": node.num, "i": 0, "mode": 1, "invertido": True, "targetZoneId": 1})
    farm.run(120)
    assert not st.valve_open[0]
    before = len(history(gw))
    node.set_input(DIN[0], False)
    farm.until(lambda: st.valve_open[0], 40, "the level to open")
    for _ in range(30):
        farm.run(10)
        assert st.valve_open[0], "closed while the level was still there"
    node.set_input(DIN[0], True)
    farm.until(lambda: not st.valve_open[0], 40, "the end of the level to close")
    farm.run(20)
    assert [r[1] for r in history(gw)[before:] if r[4] == st.num] == [0, 1]


def test_followed_level_spares_the_channel(make_farm):
    """An open zone is renewed at a third of its default time, not every minute: each renewal is four messages."""
    farm = make_farm()
    gw, st = farm.nodes[:2]
    know_the_boards(farm, gw)
    gw.ok("POST", "/api/gateway/zones", {"id": 1, "name": "Z1", "node": st.num, "tipo": 0, "index": 0, "maxMin": 30, "padraoMin": 10})
    farm.run(60)
    st.set_input(DIN[0], True)
    gw.ok("POST", "/api/gateway/acionamento/entrada", {"node": st.num, "i": 0, "mode": 1, "invertido": True, "targetZoneId": 1})
    farm.run(120)
    st.set_input(DIN[0], False)
    farm.until(lambda: st.valve_open[0], 40, "the level to open")
    for _ in range(125):  # longer than two default times
        farm.run(10)
        assert st.valve_open[0], "closed while the level was still there"
    opens = sum("sent cmd zone=1" in line and "action=1" in line for line in gw.read_log().splitlines())
    assert opens <= 8, f"{opens} open commands in 21 min"


# --- Remote access: the app on the other side of the MQTT server ---
APP = 13  # origin in the event log


def test_app_opens_and_closes_a_zone(make_farm):
    """The way of a remote command: server, gateway, radio, valve, and back in the summary."""
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    app = connect(gw)
    assert app.state() == "conectado"
    assert app.zone(1) == (False, 0)
    app.ok("POST", "/command", {"kind": "open", "zoneId": 1, "durationS": 300})
    farm.until(lambda: st.valve_open[0], 30, "the valve to open")
    farm.until(lambda: app.zone(1)[0], 20, "the summary to show the zone open")
    assert 240 < app.zone(1)[1] <= 300
    app.ok("POST", "/command", {"kind": "close_all"})
    farm.until(lambda: not st.valve_open[0], 30, "the valve to close")
    farm.until(lambda: not app.zone(1)[0], 20, "the summary to show the zone closed")
    assert (APP, 0, 1, 0, st.num) in history(gw), history(gw)


def test_app_and_panel_show_the_same_farm(make_farm):
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    app = connect(gw)
    for route in ("zones", "programs", "groups", "stations", "sensors", "interlocks", "levels", "acionamento", "remote", "alerts",
                  "weather", "survey"):
        remote, local = app.ok("GET", "/" + route), gw.ok("GET", "/api/gateway/" + route)
        assert type(remote) is type(local) and (route != "zones" or remote == local), (route, remote, local)
    rev = app.summary["rev"]["zonas"]
    farm.zone(gw, 2, st, 1)  # on the panel
    farm.until(lambda: app.summary["rev"]["zonas"] != rev, 20, "the app to hear that the zones changed")
    assert [z["name"] for z in app.ok("GET", "/zones")] == ["Z1", "Z2"]
    renamed = {"id": 2, "name": "Pomar João", "node": st.num, "tipo": 0, "index": 1, "maxMin": 30, "padraoMin": 10}
    app.ok("POST", "/zones", renamed)  # on the app
    assert gw.ok("GET", "/api/gateway/zones")[1]["name"] == "Pomar João"
    program = {"id": 1, "daysMask": 127, "startMinute": 300, "enabled": False, "steps": [{"zoneId": 1, "durationMin": 5}]}
    app.ok("POST", "/programs", program)
    assert len(gw.ok("GET", "/api/gateway/programs")) == 1


def test_what_the_app_may_not_do(make_farm):
    """Every refusal leaves the valves alone, and a request delivered twice runs once."""
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    app = connect(gw)
    opening = {"kind": "open", "zoneId": 1, "durationS": 300}
    for method, route, body in (("GET", "/export", None), ("GET", "/mqtt", None), ("POST", "/mqtt", {"ativo": False}), ("POST", "/import", {}),
                                ("POST", "/stations/delete", {"node": st.num}), ("POST", "/command", {"kind": "approve_pairing"}),
                                ("GET", "/node/wifi", None)):
        assert app.ask(method, route, body)[0] == 403, (method, route)
        farm.run(0.3)
    now = EPOCH0 + farm.now // US
    assert app.ask("POST", "/command", opening, s="00000001")[0] == 409
    assert app.ask("POST", "/command", opening, t=now - 600)[0] == 408
    farm.run(1)
    assert app.ask("POST", "/command", opening, t=None)[0] == 408
    assert app.ask("POST", "/command", opening, v=2)[0] == 400
    farm.run(10)
    assert not st.valve_open[0] and not [h for h in farm.history if h[1] == "st1" and h[3]], farm.history

    app.ok("POST", "/command", opening)
    farm.until(lambda: st.valve_open[0], 30, "the valve to open")
    again = app.post("POST", "/command", {"kind": "close", "zoneId": 1})
    farm.until(lambda: not st.valve_open[0], 30, "the valve to close")
    app.ok("POST", "/command", opening)
    farm.until(lambda: st.valve_open[0], 30, "the valve to open again")
    assert app.ask("POST", "/command", {"kind": "close", "zoneId": 1}, id=again[1])[0] == 200
    farm.run(20)
    assert app.answers[again][-1]["dup"] is True and st.valve_open[0], "a repeated request ran again"

    burst = [app.post("GET", "/zones") for _ in range(8)]
    farm.run(5)
    status = [app.answers[k][0]["st"] for k in burst]
    assert status.count(200) == 5 and status.count(429) == 3, status


def test_farm_works_without_the_server(make_farm):
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    farm.limits[("st1", "valve", 0)] = 125
    app = connect(gw)
    old = app.session
    app.ok("POST", "/command", {"kind": "open", "zoneId": 1, "durationS": 120})
    farm.until(lambda: st.valve_open[0], 30, "the valve to open")
    app.fall()
    farm.run(5)
    assert app.state() == "conexao_perdida"
    farm.until(lambda: not st.valve_open[0], 130, "the timer, with the server away")
    assert command(farm, "open", 1, 60)[0] == 200
    farm.until(lambda: st.valve_open[0], 30, "the panel to open the valve")
    app.rise()
    farm.until(lambda: app.summary["sessao"] == app.session != old, 30, "the new session")
    assert app.zone(1)[0], "the summary after the return has the present state"
    # Held by the network since before the fall: it must not run now
    assert app.ask("POST", "/command", {"kind": "close", "zoneId": 1}, s=old)[0] == 409
    farm.run(5)
    assert st.valve_open[0]


def test_remote_login(make_farm):
    """A wrong password is reported, the right one survives a power cut, the password is never shown, a reset erases it."""
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    app = connect(gw, senha="errada")
    farm.until(lambda: app.state() == "senha_recusada", 30, "the refusal")
    assert command(farm, "open", 1, 60)[0] == 200
    farm.until(lambda: st.valve_open[0], 30, "the farm to work meanwhile")
    connect(gw)
    config = gw.ok("GET", "/api/gateway/mqtt")
    assert config["temSenha"] and config["usuario"] == LOGIN["usuario"] and LOGIN["senha"] not in json.dumps(config)
    assert LOGIN["senha"] not in json.dumps(gw.ok("GET", "/api/gateway/export"))
    farm.run(70)
    gw.power_off()
    farm.run(5)
    gw.power_on()
    farm.until(lambda: app.online, 60, "the gateway to connect by itself after the power cut")
    # Another server must not receive the saved password
    moved = {"ativo": True, **LOGIN, "servidor": "203.0.113.7"}
    del moved["senha"]
    assert gw.http("POST", "/api/gateway/mqtt", moved)[0] == 400
    gw.ok("POST", "/api/gateway/mqtt", {"ativo": False, **LOGIN})
    farm.run(5)
    assert app.state() == "desligado" and not app.online
    boots = gw.boots
    gw.http("POST", "/api/node/node/reset", {})
    farm.until(lambda: gw.boots > boots, 200, "the reset")
    farm.run(10)
    farm.provision(gw, 1)
    config = gw.ok("GET", "/api/gateway/mqtt")
    assert not config["temSenha"] and not config["usuario"], config


def test_names_follow_the_devices(make_farm):
    """The farm and the station can be renamed on their own pages, and a station's name is the same on both sides."""
    farm = make_farm(1)
    gw, st = farm.nodes

    def at_gateway():
        return gw.ok("GET", "/api/gateway/stations")[0]["name"]

    def at_station():
        return st.ok("GET", "/api/node/node")["name"]

    gw.ok("POST", "/api/gateway/farm-name", {"nome": "Sítio São João"})
    assert gw.ok("GET", "/api/gateway/overview")["farmName"] == "Sítio São João"
    assert next(n["name"] for n in gw.ok("GET", "/api/gateway/acionamento")["nodes"] if n["isSelf"]) == "Gateway"

    st.ok("POST", "/api/node/name", {"nome": "Horta"})
    farm.until(lambda: at_gateway() == "Horta", 60, "the gateway to learn the name")
    gw.ok("POST", "/api/gateway/stations/config", {"node": st.num, "name": "Pomar"})
    farm.until(lambda: at_station() == "Pomar", 60, "the station to learn the name")
    farm.run(120)
    assert (at_gateway(), at_station()) == ("Pomar", "Pomar")

    assert st.http("POST", "/api/node/name", {"nome": ""})[0] == 400
    # Changed while the station is off: it gets there after the station is back.
    st.power_off()
    gw.ok("POST", "/api/gateway/stations/config", {"node": st.num, "name": "Estufa"})
    farm.run(100)
    st.power_on()
    farm.until(lambda: at_station() == "Estufa", 400, "the station to learn the name after an outage")
    for node in (gw, st):
        node.power_off()
        node.power_on()
    farm.run(10)
    assert (at_gateway(), at_station()) == ("Estufa", "Estufa")
    assert gw.ok("GET", "/api/gateway/overview")["farmName"] == "Sítio São João"


@pytest.mark.parametrize("pump_at", ["gateway", "same", "other"])
@pytest.mark.parametrize("float_at", ["gateway", "station"])
def test_float_on_an_input_drives_a_pump_anywhere(make_farm, float_at, pump_at):
    """The float is a contact on a digital input. Closed = the tank is low."""
    farm = make_farm(2)
    gw, a, b = farm.nodes
    know_the_boards(farm, gw)
    owner = gw if float_at == "gateway" else a
    pump = {"gateway": gw, "same": owner, "other": b}[pump_at]
    farm.zone(gw, 1, pump, 0, tipo=1, max_min=60)
    owner.din(2, False)
    rule = {"id": 0, "sensorNode": owner.num, "sensorIdx": 6, "ligaQuandoAtivo": True, "targetZoneId": 1, "minOnS": 60,
            "minOffS": 60, "staleTimeoutS": 600, "mensagem": ""}
    gw.ok("POST", "/api/gateway/levels", rule)
    farm.run(120)
    assert not pump.gpo[0]
    assert "NIVEL" not in json.dumps(gw.ok("GET", "/api/gateway/alerts")).upper()

    entry = {"node": owner.num, "i": 2, "mode": 3, "invertido": True, "targetZoneId": 1}
    assert gw.http("POST", "/api/gateway/acionamento/entrada", entry)[0] == 400  # taken by the rule
    owner.din(2, True)
    farm.until(lambda: pump.gpo[0], 60, "the pump to start")
    owner.din(2, False)
    farm.run(20)
    assert pump.gpo[0]  # the least time on
    farm.until(lambda: not pump.gpo[0], 90, "the pump to stop")

    owner.power_off()
    farm.run(5)
    owner.power_on()
    owner.din(2, True)
    farm.until(lambda: pump.gpo[0], 240, "the pump to start after an outage of the board of the float")
    if owner is not gw and pump is not owner:
        owner.power_off()  # nobody watches the tank any more
        farm.until(lambda: not pump.gpo[0], 3700, "the pump to stop without its float", poll=5)
        return
    gw.ok("POST", "/api/gateway/levels/delete", {"id": 1})
    farm.until(lambda: not pump.gpo[0], 60, "the pump to stop with its rule deleted")
    farm.run(120)
    gw.ok("POST", "/api/gateway/acionamento/entrada", entry)  # the input is free again
    rule["sensorIdx"] = 6
    assert gw.http("POST", "/api/gateway/levels", rule)[0] == 400  # and now it is a button


def test_app_approves_the_board_it_names(make_farm):
    """Another board that calls at the same time must not get the key of the farm."""
    farm = make_farm(0)
    gw = gw_of(farm)
    a, b = farm.add("st1"), farm.add("st2")
    farm.run(8)
    for st in (a, b):
        farm.provision(st, ESTACAO)
    app = connect(gw)
    a.press()
    farm.until(lambda: app.summary["geral"]["pairingPending"], 60, "the request to reach the app")
    assert app.summary["geral"]["pairingNodeId"] == a.num
    b.press()
    app.ok("POST", "/command", {"kind": "approve_pairing", "node": a.num})
    farm.until(lambda: farm.bound(a) == gw.num, 60, "the approved station to pair", poll=2)
    farm.run(110)  # the rest of both windows
    assert farm.bound(b) == 0 and [s["node"] for s in gw.ok("GET", "/api/gateway/stations")] == [a.num]
    assert (13, 5, 0, 0, a.num) in history(gw), history(gw)  # by the app


def test_hours_of_each_output_are_counted(make_farm):
    """On the gateway and on a station, through a power cut, with the partial zeroed from the app."""
    farm = make_farm(1)
    gw, st = farm.nodes
    farm.zone(gw, 1, st)
    farm.zone(gw, 2, gw, 0, tipo=1)
    farm.zone(gw, 3, gw, 1, tipo=1)
    app = connect(gw)
    for zone in (1, 2):
        command(farm, "open", zone, 600)
    farm.run(700)
    use = {u["id"]: u for u in app.ok("GET", "/usage")}
    assert all(585 <= use[z]["totalS"] <= 630 and use[z]["partidas"] == 1 and use[z]["dias"][0] == use[z]["totalS"] for z in (1, 2)), use
    assert use[3]["totalS"] == use[3]["partidas"] == 0

    gw.power_off()
    farm.run(5)
    gw.power_on()
    farm.run(30)
    after = {u["id"]: u for u in gw.ok("GET", "/api/gateway/usage")}
    assert [after[z]["totalS"] for z in (1, 2)] == [use[z]["totalS"] for z in (1, 2)]
    farm.until(lambda: app.summary and gw.server.online, 60, "the gateway to be back on the server")
    app.ok("POST", "/usage/reset", {"id": 1})
    assert app.ask("POST", "/usage/reset", {"id": 3})[0] == 400
    zeroed = gw.ok("GET", "/api/gateway/usage")[0]
    assert zeroed["parcialS"] == 0 and zeroed["totalS"] == use[1]["totalS"] and zeroed["desde"] > 0


def test_event_log_names_the_zone_of_a_group_on_the_gateway(make_farm):
    """Each output once, by zone, and the request of the app tied to a board: without one the target is a group."""
    farm = make_farm(1)
    gw = farm.nodes[0]
    for zone, index, tipo in ((1, 0, 0), (2, 1, 0), (3, 0, 1)):
        farm.zone(gw, zone, gw, index, tipo=tipo)
    gw.ok("POST", "/api/gateway/groups", {"id": 1, "nome": "G", "bombaZoneId": 3, "zonas": [1, 2], "minOpen": 1, "maxOpen": 1,
                                          "transicao": 0, "overlapS": 10, "startAfterOpenS": 5, "stopBeforeCloseS": 8,
                                          "minRunMin": 1, "maxStartsHour": 6})
    app = connect(gw)
    before = len(history(gw))
    app.ok("POST", "/command", {"kind": "open", "zoneId": 2, "durationS": 300})
    farm.until(lambda: gw.gpo[0], 30, "the pump to start")
    farm.run(2)
    group, by_app = 9, 13
    assert history(gw)[before:] == [(by_app, 0, 1, 0, gw.num), (group, 0, 2, 0, gw.num), (group, 0, 3, 0, gw.num)]
    zones = {z["id"]: z["restanteS"] for z in app.ok("GET", "/zones")}
    assert 280 <= zones[2] <= 300 and 280 <= zones[3] <= 300, zones
    refused = lambda zone: app.ask("POST", "/command", {"kind": "open", "zoneId": zone, "durationS": 60})
    status, why = refused(3)
    assert (status, why["errors"]) == (400, ["abra uma válvula do grupo G e a bomba liga sozinha"])
    assert refused(9)[1]["errors"] == ["esta zona não existe mais"]
