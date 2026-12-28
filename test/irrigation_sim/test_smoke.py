"""Happy path of every feature, checked at the pins of the boards."""
import glob

import pytest
from board_soak import round_of_use, setup
from farm import DIN, SENSOR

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


@pytest.mark.parametrize("pump_on_gateway", [True, False])
def test_group_with_pump(make_farm, pump_on_gateway):
    farm, gw, st, pump = pump_farm(make_farm, pump_on_gateway)
    gw.ok("POST", "/api/gateway/groups/command", {"id": 1, "acao": "abrir", "durationS": 120})
    farm.until(lambda: pump.gpo[0], 120, "the pump to start")
    assert any(st.valve_open)
    farm.until(lambda: not pump.gpo[0], 400, "the pump to stop")
    farm.until(lambda: not any(st.valve_open), 120, "the valves to close")


def test_input_of_a_station_drives_a_zone_of_another(make_farm):
    farm = make_farm(2)
    gw, a, b = farm.nodes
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
    for node in (gw, st):
        zone = {"id": 5, "name": "Teste", "node": node.num, "tipo": 0, "index": 7, "maxMin": 30, "padraoMin": 15}
        status, body = gw.http("POST", "/api/gateway/zones", zone)
        assert status != 200, node.name
        assert "válvula 8" in str(body)
    assert gw.ok("GET", "/api/gateway/zones") == []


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
