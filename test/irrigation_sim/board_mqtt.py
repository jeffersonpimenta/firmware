"""Remote access (MQTT) of a real gateway: the panel's routes, refused requests, cuts, certificates and hours of load.

    python board_mqtt.py panel --host 192.168.0.20 --save before.json        answers of every panel route
    python board_mqtt.py panel --host 192.168.0.20 --compare before.json     the same with another firmware
    python board_mqtt.py config routes refusals cuts certs silent --port COM11 --host 192.168.0.20 \\
        --broker 192.168.0.10 --login logins.json --ca ca.pem
    python board_mqtt.py soak --hours 4 ...
    python board_mqtt.py relay --hours 1 ...        then board_gateway.py --panel host.docker.internal:8080 pairs a station

Board: env irrigation_s3_bench (or irrigation_s3_station made a gateway) with a bench_mqtt_ca.h beside its variant.h that
defines IRRIGATION_MQTT_TEST_CA, the authority of the test server, and IRRIGATION_BENCH_TRACE, the pins on the serial port.
Server: a container (--container) with Mosquitto on 8883 and, for `certs`, one more port for each bad certificate.
logins.json is {"user": "password"}. Needs pyserial and paho-mqtt 2.
"""
import argparse
import csv
import json
import re
import secrets
import socket
import ssl
import subprocess
import threading
import time

from board_soak import MEMORY, TROUBLE, board_http

NET_MEMORY = re.compile(r"MQTT memory: stack min free ctl=(\d+) net=(\d+), internal=(\d+)")
PSRAM = re.compile(r"MQTT memory: PSRAM free=(\d+) min=(\d+) largest=(\d+)")
CONNECTED = re.compile(r"MQTT: connected in (\d+) ms, internal RAM (\d+) -> (\d+)")
PIN = re.compile(r"BENCH PIN (\d+) (\d+) (\d)")
VALVE_OPEN, VALVE_CLOSE = 1, 2  # pins of the coil of valve 0
BAD_PORTS = {8884: "expired", 8885: "only another name", 8886: "self-signed", 8887: "another IP"}
# Change by themselves between two readings
LIVE = {"nowEpoch", "uptimeS", "ts", "seq", "runningRemainS", "runningRemainMin", "restanteS", "remainS", "apSecondsLeft",
        "epoch", "nowLocal", "local", "lastSync", "syncAgeS", "atMs", "desdeS", "idadeS", "fetchEpoch",
        "lastSyncS", "ageS", "alertCount"}


class Failure(AssertionError):
    pass


def expect(ok, what):
    if not ok:
        raise Failure(what)


def until(check, seconds, what, poll=0.2):
    end = time.time() + seconds
    while time.time() < end:
        got = check()
        if got:
            return got
        time.sleep(poll)
    raise Failure(f"not in {seconds} s: {what}")


class Board:
    """The serial port of the board: its memory, its problems and the pulses of its valves."""

    def __init__(self, port, out):
        import serial

        self.serial, self.port, self.start = serial, port, time.time()
        self.memory, self.net, self.psram, self.connects, self.trouble, self.pins = [], [], [], [], [], []
        self.stop = threading.Event()
        self.log = open(out + ".log", "a", encoding="utf-8")
        self.table = open(out + ".csv", "a", newline="")
        self.thread = threading.Thread(target=self.listen, daemon=True)
        self.thread.start()

    def listen(self):
        link, rows = None, csv.writer(self.table)
        while not self.stop.is_set():
            try:
                link = link or self.serial.Serial(self.port, 115200, timeout=1)
                line = link.readline().decode(errors="replace").strip()
            except self.serial.SerialException:  # the USB port goes away when the board restarts
                link = None
                time.sleep(1)
                continue
            if not line:
                continue
            now = round(time.time() - self.start, 1)
            self.log.write(f"{now} {line}\n")
            self.log.flush()
            if found := PIN.search(line):
                self.pins.append((time.time(), int(found[2]), int(found[3])))
            if TROUBLE.search(line):
                self.trouble.append((now, line))
                print("!!", now, line, flush=True)
            for pattern, kept in ((MEMORY, self.memory), (NET_MEMORY, self.net), (PSRAM, self.psram), (CONNECTED, self.connects)):
                if found := pattern.search(line):
                    kept.append((now, *map(int, found.groups())))
                    rows.writerow([pattern.pattern[:19], *kept[-1]])
                    self.table.flush()
        if link:
            link.close()

    def pulses(self, since, pin):
        return [t for t, p, level in self.pins if p == pin and level and t >= since]

    def close(self):
        self.stop.set()
        self.thread.join()


class App:
    """The phone: one login, one CID."""

    def __init__(self, args, user, password):
        import paho.mqtt.client as mqtt

        self.user, self.cid = user, secrets.token_hex(8)
        self.answers, self.state, self.summary, self.summary_at, self.summaries = {}, {}, {}, 0, 0
        self.client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="app-" + self.cid)
        self.client.username_pw_set(user, password)
        self.client.tls_set(ca_certs=args.ca, cert_reqs=ssl.CERT_REQUIRED)
        self.client.reconnect_delay_set(1, 5)
        self.client.on_connect = lambda c, *_: c.subscribe(
            [(self.topic("gw/estado"), 1), (self.topic("gw/resumo"), 0), (self.topic("gw/resposta/" + self.cid), 1)])
        self.client.on_message = self.received
        self.client.connect(args.broker, args.mqtt_port, keepalive=30)
        self.client.loop_start()

    def topic(self, rest):
        return f"fazenda/{self.user}/{rest}"

    def received(self, client, _, m):
        data = json.loads(m.payload)
        if m.topic.endswith("gw/estado"):
            self.state = data
        elif m.topic.endswith("gw/resumo"):
            self.summary, self.summary_at, self.summaries = data, 0 if m.retain else time.time(), self.summaries + 1
        else:
            self.answers.setdefault(data["id"], []).append((time.time(), data, len(m.payload)))

    def online(self, seconds=60):
        until(lambda: self.state.get("online"), seconds, "gateway online")

    def send(self, method, route, body=None, raw=None, **change):
        request = {"v": 1, "id": secrets.token_hex(4), "s": self.state.get("sessao", ""), "m": method, "r": "/" + route}
        if method == "POST":
            request["t"] = int(time.time())
        if body is not None:
            request["b"] = body
        request.update(change)
        payload = raw if raw is not None else json.dumps(request, ensure_ascii=False, separators=(",", ":"))
        self.client.publish(self.topic(f"app/{self.cid}/pedido"), payload, qos=1)
        return request["id"]

    def ask(self, method, route, body=None, wait=10, **change):
        asked = self.send(method, route, body, **change)
        until(lambda: asked in self.answers, wait, f"answer to {method} {route}", poll=0.01)
        return self.answers[asked][0][1]

    def close(self):
        self.client.disconnect()
        self.client.loop_stop()


# ---------------------------------------------------------------- the panel


def panel_calls(me):
    """Every route once with an empty farm, once in use and once refused, leaving the farm empty again."""
    gets = ["overview", "alerts", "stations", "zones", "programs", "interlocks", "sensors", "groups", "groups/status", "levels",
            "remote", "survey", "time", "weather", "acionamento", "audit?fmt=json&n=3", "audit?fmt=csv&n=2", "audit?n=x"]
    calls = [("GET", g, None) for g in gets]

    def post(route, *bodies):
        calls.extend(("POST", route, b) for b in bodies)

    zone = {"name": "Zona ç", "node": me, "tipo": 0, "index": 0, "maxMin": 30, "padraoMin": 5}
    post("zones", {"id": 1, **zone}, {"id": 2, **zone, "index": 1}, {"id": 3, **zone, "tipo": 1}, {"id": 0}, b'{"id":',
         {"id": 9, "name": "x" * 700})
    program = {"id": 1, "daysMask": 0, "startMinute": 60, "steps": [{"zoneId": 1, "durationMin": 5}]}
    post("programs", program, {"id": 1}, {"x": "y" * 1100})
    post("programs/toggle", {"id": 1, "enabled": False}, {"id": 77, "enabled": True})
    post("groups", {"id": 0, "nome": "Bancada", "bombaZoneId": 3, "zonas": [2], "minOpen": 1, "maxOpen": 1, "transicao": 0,
                    "overlapS": 5, "startAfterOpenS": 5, "stopBeforeCloseS": 5, "minRunMin": 0, "maxStartsHour": 0}, {"id": 0})
    post("levels", {"id": 0, "sensorNode": me, "sensorIdx": 0, "targetZoneId": 1, "ligaQuandoAtivo": True}, {"id": 0})
    post("interlocks", {"id": 5, "tipo": 0, "node": me, "sensor": 0, "condicao": 0, "valor": -99999, "acao": 0, "zonas": [2]}, {})
    post("sensors/name", {"node": me, "sensor": 0, "nome": "Pressão"}, {"node": 0})
    post("remote", {"targetZoneId": 77, "triggers": []}, {})
    post("remote/command", {"targetZoneId": 77}, {})
    post("weather/config", {"enabled": False, "lat": -15.79, "lon": -47.88}, {"enabled": True, "lat": 95, "lon": 1}, {})
    post("weather/rule", {"nome": "Chuva", "limiarMm": 5, "limiarPct": 60, "zonaIds": [1]}, {"nome": ""})
    post("weather/refresh", {})
    post("timezone", {"tz": "nenhum"}, {})
    post("acionamento/entrada", {"node": me, "i": 0, "mode": 1, "targetZoneId": 77}, {})
    post("acionamento/entrada/delete", {"node": 1, "i": 0}, {})
    post("stations/pulse", {"node": 7, "tipo": 0, "index": 0}, {})
    post("groups/command", {"id": 9, "acao": "abrir", "durationS": 60}, {})
    post("command", {"kind": "open", "zoneId": 77, "durationS": 60}, {"kind": "open", "zoneId": 1, "durationS": 0},
         {"kind": "nada"}, {})
    calls += [("GET", g, None) for g in gets]
    post("levels/delete", {"id": 1}, {"id": 4})
    post("interlocks/delete", {"id": 5}, {"id": 6})
    post("weather/rule/delete", {"id": 1}, {"id": 9})
    post("groups/delete", {"id": 1}, {"id": 5})
    post("programs/delete", {"id": 1}, {"id": 9})
    post("zones/delete", {"id": 1}, {"id": 2}, {"id": 3}, {"id": 99})
    post("remote/delete", {"id": 9}, {})
    return calls


# Only for the panel: refused at a distance
LOCAL_POSTS = [("stations/config", {"node": 1}), ("stations/delete", {"node": 1}), ("import", {}), ("maint", {}),
               ("system/ble-window", {"minutes": 7}), ("time", {"epoch": 1}), ("mqtt", {})]


def still(data):
    if isinstance(data, dict):
        return {k: still(v) for k, v in data.items() if k not in LIVE}
    return [still(v) for v in data] if isinstance(data, list) else data


def shape(route, data):
    if isinstance(data, bytes):
        text = data.decode(errors="replace")
        return [text.splitlines()[0], *(row.count(",") for row in text.splitlines())] if route.startswith("audit") else text
    if route.startswith(("audit", "alerts")) and data and isinstance(data, list):
        return sorted(data[0])  # the rows depend on what the board did before
    if route.startswith("export") and isinstance(data, dict):
        return sorted(data)  # has the radio key: only the names of the fields are kept
    return still(data)


def panel(args):
    """All the routes over HTTP, saved or compared with those of another firmware."""
    http = board_http(args.host)
    me = http("GET", "/api/gateway/overview")[1]["selfNode"]
    http("POST", "/api/gateway/weather/config", {"enabled": False, "lat": -15.79, "lon": -47.88})
    got = []
    for method, route, body in panel_calls(me) + [("POST", r, b) for r, b in LOCAL_POSTS if r != "mqtt"] + [("GET", "export", None)]:
        status, data = http(method, "/api/gateway/" + route, body)
        got.append([f"{method} {route} {body!r}"[:120], status, shape(route, data)])
    if args.save:
        with open(args.save, "w", encoding="utf-8") as f:
            json.dump(got, f, ensure_ascii=False, indent=0)
    if args.compare:
        with open(args.compare, encoding="utf-8") as f:
            before = json.load(f)
        got = json.loads(json.dumps(got))
        expect(len(before) == len(got), f"{len(before)} answers before, {len(got)} now")
        different = [(b, g) for b, g in zip(before, got) if b != g]
        for b, g in different:
            print(f"   before {json.dumps(b, ensure_ascii=False)[:600]}\n   now    {json.dumps(g, ensure_ascii=False)[:600]}")
        expect(not different, f"{len(different)} answers changed")
    codes = {}
    for _, status, _ in got:
        codes[status] = codes.get(status, 0) + 1
    print(f"   {len(got)} answers, by status {codes}")
    expect(0 not in codes, "a request without an answer")


def configure(http, args, user, password, port=None, server=None, on=True):
    body = {"ativo": on, "servidor": server or args.broker, "porta": port or args.mqtt_port, "usuario": user}
    if password:
        body["senha"] = password
    status, data = http("POST", "/api/gateway/mqtt", body)
    expect(status == 200, f"remote access not saved: {status} {data}")
    expect(not password or password not in json.dumps(data), "the password came back")
    return data


def config(args, run):
    """GET and POST /api/gateway/mqtt: validation, and the password never comes back."""
    http = run.http
    base = {"ativo": True, "servidor": args.broker, "porta": args.mqtt_port, "usuario": run.user, "senha": run.password}
    for change in ({"servidor": "https://x"}, {"servidor": ""}, {"porta": 0}, {"porta": 70000}, {"usuario": "a/b"}, {"usuario": "A"},
                   {"usuario": "a+"}, {"senha": "x" * 65}):
        status, data = http("POST", "/api/gateway/mqtt", {**base, **change})
        expect(status == 400 and data.get("errors"), f"{change} accepted: {status} {data}")
    expect(http("POST", "/api/gateway/mqtt", b"{")[0] == 400, "broken JSON accepted")
    configure(http, args, run.user, run.password)
    status, data = http("GET", "/api/gateway/mqtt")
    expect(status == 200 and data["temSenha"] is True, data)
    expect(set(data) == {"ativo", "servidor", "porta", "usuario", "temSenha", "estado", "haS"}, sorted(data))
    configure(http, args, run.user, None)  # nothing changed: keeps the password
    status, data = http("POST", "/api/gateway/mqtt", {"ativo": True, "servidor": "outro.example", "porta": args.mqtt_port, "usuario": run.user})
    expect(status == 400, f"another server got the saved password: {status} {data}")
    for url in ("/api/gateway/mqtt", "/api/gateway/export", "/api/gateway/audit?n=20", "/api/node/node", "/api/node/node/backup"):
        expect(run.password not in str(http("GET", url)[1]), f"password in {url}")
    until(lambda: state(http) == "conectado", 60, "conectado")


def state(http):
    data = http("GET", "/api/gateway/mqtt")[1]
    return data.get("estado") if isinstance(data, dict) else None


# ---------------------------------------------------------------- remote


class Run:
    """What every remote test needs: the panel, the phone, the serial port and three zones."""

    def __init__(self, args):
        with open(args.login) as f:
            self.user, self.password = next(iter(json.load(f).items()))
        self.args, self.http = args, board_http(args.host)
        self.board = Board(args.port, args.out) if args.port else None  # air_bridge.py may have the port
        time.sleep(3)  # opening the port may restart the board
        self.me = until(lambda: self.overview(), 90, "the panel")["selfNode"]
        if self.board:
            self.make_zones()
        configure(self.http, args, self.user, self.password)
        self.app = App(args, self.user, self.password)
        self.app.online(90)

    def overview(self):
        status, data = self.http("GET", "/api/gateway/overview")
        return data if status == 200 else None

    def make_zones(self):
        for zid, tipo, index in ((1, 0, 0), (2, 0, 1), (3, 1, 0)):
            self.http("POST", "/api/gateway/zones", {"id": zid, "name": f"Z{zid}", "node": self.me, "tipo": tipo, "index": index,
                                                     "maxMin": 30, "padraoMin": 5})

    def is_open(self, zid=1):
        return next(z for z in self.http("GET", "/api/gateway/zones")[1] if z["id"] == zid)["aberta"]

    def close_zone(self):
        if self.is_open():
            self.http("POST", "/api/gateway/command", {"kind": "close", "zoneId": 1, "durationS": 0})
            until(lambda: not self.is_open(), 15, "zone 1 closed")

    def container(self, action):
        subprocess.run(["docker", action, self.args.container], check=True, capture_output=True)

    def close(self):
        self.http("POST", "/api/gateway/command", {"kind": "close_all", "zoneId": 0, "durationS": 0})
        self.app.close()
        if self.board:
            self.board.close()


def routes(args, run):
    """Section 7: allowed routes answer like the panel, the others give 403."""
    http, app, wrong = run.http, run.app, []
    http("POST", "/api/gateway/command", {"kind": "close_all", "zoneId": 0, "durationS": 0})
    for zid in (1, 2, 3):
        http("POST", "/api/gateway/zones/delete", {"id": zid})
    calls = [c for c in panel_calls(run.me) if not isinstance(c[2], bytes) and not c[1].startswith("audit")]
    over = {"http": [], "mqtt": []}
    for way in over:
        for method, route, body in calls:
            if way == "http":
                status, data = http(method, "/api/gateway/" + route, body)
            else:
                time.sleep(0.21)  # 5 a second
                answer = app.ask(method, route, body)
                status, data = answer["st"], answer.get("b", b"")
            # the calls themselves raise alerts: the second pass finds more of them
            over[way].append((status, type(data) if route == "alerts" else still(data)))
    for call, a, b in zip(calls, over["http"], over["mqtt"]):
        if a != b:
            wrong.append((call[:2], str(a)[:300], str(b)[:300]))
    print(f"   {len(calls)} requests both ways, {len(wrong)} differences {wrong[:4]}")
    time.sleep(1)
    audit = app.ask("GET", "audit?fmt=json&n=250")
    expect(audit["st"] == 200 and any(r["origem"] == 13 for r in audit["b"]), "no event of origin App")
    refused = LOCAL_POSTS + [("command", {"kind": "approve_pairing"}), ("survey/clear", {}), ("time/sync", {}), ("naoexiste", {})]
    for route, body in refused:
        time.sleep(0.21)
        expect(app.ask("POST", route, body)["st"] == 403, f"POST {route} not refused")
    for route in ("export", "mqtt", "naoexiste", "../node/wifi", "node/node", "import"):
        time.sleep(0.21)
        expect(app.ask("GET", route)["st"] == 403, f"GET {route} not refused")
    time.sleep(0.5)
    big = app.ask("GET", "audit?fmt=json&n=500")
    print(f"   {len(refused) + 6} local routes refused; audit n=250 {len(audit['b'])} rows, n=500 gives {big['st']}")
    run.make_zones()
    expect(not wrong, wrong)


def refusals(args, run):
    """Section 11.3: repeated, late, old session, retained or malformed requests never move the valve."""
    app, board, begin = run.app, run.board, {"kind": "open", "zoneId": 1, "durationS": 60}
    run.close_zone()
    time.sleep(1)
    start, before = time.time(), run.is_open()
    bad = {
        "late 40 s": (408, {"t": int(time.time()) - 40}), "early 40 s": (408, {"t": int(time.time()) + 40}),
        "old session": (409, {"s": "00000001"}), "no session": (409, {"s": ""}), "version 2": (400, {"v": 2}),
    }
    for what, (code, change) in bad.items():
        got = app.ask("POST", "command", begin, **change)
        expect(got["st"] == code, f"{what}: {got}")
        time.sleep(0.25)
    good = {"v": 1, "s": app.state["sessao"], "t": int(time.time()), "m": "POST", "r": "/command", "b": begin}
    text = json.dumps({**good, "id": "aaaaaaaa"})
    broken = {"cut short": text[:-1], "two objects": text * 2, "not JSON": "abre", "bad id": text.replace("aaaaaaaa", "XX"),
              "repeated key": text[:-1] + ',"m":"GET"}', "too big": text[:-1] + ',"x":"' + "y" * 5000 + '"}',
              "NUL": text[:20] + "\0" + text[20:], "deep": "[" * 3000}
    for raw in broken.values():
        app.send("POST", "command", raw=raw)
        time.sleep(0.25)
    mine = app.topic(f"app/{app.cid}/pedido")
    app.client.publish(app.topic("app/0123/pedido"), text, qos=1)
    app.client.publish(app.topic(f"app/{app.cid[:-1]}X/pedido"), text, qos=1)
    time.sleep(1)
    expect(not run.is_open() and not board.pulses(start, VALVE_OPEN), "a malformed request moved the valve")
    app.client.publish(mine, json.dumps({**good, "id": "aaaaaaaa", "t": int(time.time())}), qos=1)  # the test can move the valve
    until(run.is_open, 5, "the good request opened zone 1")
    time.sleep(1)
    opened = board.pulses(start, VALVE_OPEN)
    expect(before is False and len(opened) == 1, f"pulses to open: {len(opened)}")
    run.close_zone()
    time.sleep(2)
    since = time.time()
    for _ in range(3):
        app.client.publish(mine, json.dumps({**good, "id": "aaaaaaaa", "t": int(time.time())}), qos=1)
        time.sleep(0.3)
    until(lambda: any(a[1].get("dup") for a in app.answers.get("aaaaaaaa", [])), 5, "dup")
    # A retained request is delivered when the gateway subscribes: it must be there before the gateway comes back.
    configure(run.http, args, run.user, None, on=False)
    until(lambda: app.state.get("online") is False, 15, "gateway offline")
    fresh = json.dumps({**good, "id": "bbbbbbbb", "t": int(time.time())})
    app.client.publish(mine, fresh, qos=1, retain=True)
    app.client.publish(app.topic("app/ffffffffffffffff/pedido"), fresh.replace("bbbbbbbb", "cccccccc"), qos=1)  # lost on purpose
    configure(run.http, args, run.user, None)
    app.online()
    time.sleep(5)
    app.client.publish(mine, "", qos=1, retain=True)
    expect(not run.is_open() and not board.pulses(since, VALVE_OPEN), "a repeated or retained request moved the valve")
    expect("bbbbbbbb" not in app.answers, "a retained request was answered")
    burst = [app.send("GET", "time") for _ in range(20)]
    until(lambda: all(b in app.answers for b in burst), 15, "20 answers")
    codes = [app.answers[b][0][1]["st"] for b in burst]
    expect(codes.count(200) >= 5 and codes.count(429) >= 5, f"burst: {codes}")
    print(f"   {len(bad)} refused with a code, {len(broken) + 2} dropped, 1 opened, repeats and retained ignored, "
          f"burst of 20: {codes.count(200)} answered and {codes.count(429)} times 429")


def opens_for(run, seconds, action):
    """Opens zone 1 by MQTT, breaks something, and measures when the pin that closes the valve moved."""
    run.close_zone()
    time.sleep(1)
    start = time.time()
    got = run.app.ask("POST", "command", {"kind": "open", "zoneId": 1, "durationS": seconds})
    expect(got["st"] == 200, got)
    opened = until(lambda: run.board.pulses(start, VALVE_OPEN), 5, "pulse to open")[0]
    action()
    closed = until(lambda: run.board.pulses(opened, VALVE_CLOSE), seconds + 30, "pulse to close")[0]
    expect(abs(closed - opened - seconds) < 5, f"closed after {closed - opened:.1f} s instead of {seconds}")
    return closed - opened


def steady(http, seconds):
    """Asks the panel all the time: the slowest answer shows whether something held the main loop."""
    slowest, end, n = 0, time.time() + seconds, 0
    while time.time() < end:
        t = time.time()
        expect(http("GET", "/api/gateway/time")[0] == 200, "the panel stopped")
        slowest, n = max(slowest, time.time() - t), n + 1
        time.sleep(0.05)
    return slowest, n


def cuts(args, run):
    """Section 11.5: the server dies, or goes quiet, with a zone open."""
    for kill, back in (("kill", "start"), ("pause", "unpause")):
        slow = []
        took = opens_for(run, 40, lambda: (run.container(kill), slow.extend(steady(run.http, 30))))
        print(f"   server {kill}: zone closed after {took:.1f} s, slowest of {slow[1]} panel answers {slow[0] * 1000:.0f} ms, "
              f"state {state(run.http)}")
        old = run.app.state.get("sessao")
        run.container(back)
        until(lambda: state(run.http) == "conectado", 420, "back online", poll=2)
        until(lambda: run.app.state.get("sessao"), 60, "a session")
        print(f"   back online, session {'new' if run.app.state['sessao'] != old else 'the same'}")


def certs(args, run):
    """Section 11.6: a certificate that is expired, of another name or address, or signed by nobody is refused."""
    for port, what in BAD_PORTS.items():
        configure(run.http, args, run.user, run.password, port=port)
        time.sleep(1)
        got = until(lambda: (lambda s: s if s not in ("conectando", "desligado", "conectado", None) else None)(state(run.http)), 60, what)
        print(f"   {what}: {got}")
        expect(got == "certificado_invalido", f"{what}: {got}")
    if args.server_name:
        configure(run.http, args, run.user, run.password, server=args.server_name)
        time.sleep(1)
        until(lambda: state(run.http) == "conectado", 60, "by name")
        print("   the server by its name: conectado")
    configure(run.http, args, run.user, "errada" + secrets.token_hex(4))
    until(lambda: state(run.http) == "senha_recusada", 60, "senha_recusada")
    configure(run.http, args, run.user, run.password, server="nao-existe.invalid")
    until(lambda: state(run.http) == "servidor_ausente", 60, "servidor_ausente")
    configure(run.http, args, run.user, run.password)
    until(lambda: state(run.http) == "conectado", 60, "conectado")
    print("   wrong password: senha_recusada, unknown name: servidor_ausente, right ones: conectado")


def silent(args, run):
    """A server that accepts the connection and says nothing: the panel and the valves go on."""
    quiet, seen = socket.create_server(("0.0.0.0", args.quiet_port)), []

    def accept():
        while True:
            try:
                seen.append(quiet.accept()[0])
            except OSError:
                return

    threading.Thread(target=accept, daemon=True).start()
    slow = []

    def cut():
        configure(run.http, args, run.user, run.password, port=args.quiet_port)
        slow.extend(steady(run.http, 25))

    took = opens_for(run, 30, cut)
    got = state(run.http)
    quiet.close()
    for s in seen:
        s.close()
    expect(seen, "the board never reached the quiet server: is the port closed by the firewall?")
    print(f"   zone closed after {took:.1f} s, slowest of {slow[1]} panel answers {slow[0] * 1000:.0f} ms, {len(seen)} connections, {got}")
    expect(slow[0] < 2, "the main loop was held")
    configure(run.http, args, run.user, run.password)
    run.app.online(60)


def soak(args, run):
    """Section 11.8: a request a second, the panel open, the weather on and a new TLS connection every 5 minutes."""
    http, app, board = run.http, run.app, run.board
    http("POST", "/api/gateway/weather/config", {"enabled": True, "lat": -15.79, "lon": -47.88})
    gets = ["overview", "zones", "stations", "audit?fmt=json&n=250", "programs", "weather", "groups/status", "sensors", "acionamento", "alerts"]
    start, codes, lost, slowest, largest = time.time(), {}, 0, 0, 0
    first, panel_bad, stop = len(board.connects), [], threading.Event()

    def look():
        n = 0
        while not stop.is_set():
            for url in ("/api/gateway/overview", "/api/gateway/zones", "/api/gateway/mqtt"):
                if (status := http("GET", url)[0]) != 200:
                    panel_bad.append((int(time.time() - start), url, status))
            if n % 30 == 0:
                http("GET", "/irrigacao/gateway/index.html")
            if n % 60 == 0:
                http("POST", "/api/gateway/weather/refresh", {})
            n += 1
            stop.wait(5)

    watcher = threading.Thread(target=look)
    watcher.start()
    renewed, n, reported = time.time(), 0, 0
    try:
        while time.time() - start < args.hours * 3600:
            began = time.time()
            if began - renewed > 300:
                renewed = began
                configure(http, args, run.user, run.password)  # saving again is a new connection
            if not app.state.get("online") or state(http) != "conectado":
                time.sleep(0.5)
            else:
                post = n % 20 == 0
                try:
                    asked = (app.send("POST", "command", {"kind": "open" if n % 40 == 0 else "close", "zoneId": args.zone, "durationS": 60})
                             if post else app.send("GET", gets[n % len(gets)]))
                    at, data, size = until(lambda: app.answers.pop(asked, None), 10, "answer", poll=0.01)[0]
                    codes[data["st"]] = codes.get(data["st"], 0) + 1
                    slowest, largest = max(slowest, at - began), max(largest, size)
                except Failure:
                    lost += 1
                n += 1
            if time.time() - reported > 300:
                reported = time.time()
                print(f"{(reported - start) / 60:.0f} min: {n} requests {codes}, {lost} lost, slowest {slowest:.1f} s, largest {largest} B, "
                      f"{len(board.connects) - first} connections, RAM {board.memory[-1][1:] if board.memory else '-'}, "
                      f"stacks {board.net[-1][1:] if board.net else '-'}, panel {len(panel_bad)} bad, log {len(board.trouble)}", flush=True)
            time.sleep(max(0, 1 - (time.time() - began)))
    finally:
        stop.set()
        watcher.join()
    ram = [m for m in board.memory if m[0] >= start - board.start]
    expect(len(ram) >= 6, "too few memory samples")
    third = len(ram) // 3
    early, late = (sorted(m[1] for m in part)[len(part) // 2] for part in (ram[:third], ram[-third:]))
    worst = min(m[2] for m in ram)
    print(f"   internal RAM: worst moment {worst} B, median of the first third {early} B and of the last {late} B, "
          f"largest block {min(m[3] for m in ram)} B, loop stack {min(m[4] for m in ram)} B")
    if board.net:
        print(f"   free stack: mqttctl {min(s[1] for s in board.net)} B, mqtt_task {min(s[2] for s in board.net if s[2])} B; "
              f"internal RAM taken by a connection: up to {max(c[2] - c[3] for c in board.connects)} B")
    if board.psram:
        print(f"   PSRAM: {min(p[2] for p in board.psram)} B free at the worst moment, {board.psram[-1][1]} B now, "
              f"largest block {min(p[3] for p in board.psram)} B; connection in {min(c[1] for c in board.connects)} to "
              f"{max(c[1] for c in board.connects)} ms")
        expect(min(p[2] for p in board.psram) >= 512 * 1024, "less than 512 KB of PSRAM")
    print(f"   {n} requests {codes}, {lost} lost, slowest {slowest:.1f} s; panel refused {panel_bad[:5]}; log {board.trouble[:5]}")
    expect(worst >= 60000, "less than 60 KB of internal RAM")
    expect(early - late <= args.limit, "the internal RAM keeps going down")
    expect(not board.trouble and lost <= n / 200 and len(panel_bad) <= 5, "errors on the way")


def relay(args, run):
    """A panel made of MQTT on --relay-port, for board_gateway.py: what is refused at a distance goes to the board itself."""
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

    asking, used = threading.Lock(), {"mqtt": 0, "http": 0}

    class Panel(BaseHTTPRequestHandler):
        def do_GET(self):
            body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
            status, route = 403, self.path.removeprefix("/api/gateway/")
            if route != self.path:
                with asking:
                    time.sleep(0.21)
                    try:
                        answer = run.app.ask(self.command, route, json.loads(body) if body else None)
                        status, data = answer["st"], answer.get("b", {})
                    except Failure:
                        status, data = 504, {}
            way = "http" if status in (403, 507) else "mqtt"
            if way == "http":
                status, data = run.http(self.command, self.path, body or None)
            used[way] += 1
            raw = data if isinstance(data, bytes) else json.dumps(data).encode()
            self.send_response(status or 502)
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

        do_POST = do_GET

        def log_message(self, *_):
            pass

    server = ThreadingHTTPServer(("0.0.0.0", args.relay_port), Panel)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    seen, end = None, time.time() + args.hours * 3600
    while time.time() < end:  # what the phone sees
        now = {z["id"]: z["a"] for z in run.app.summary.get("zonas", [])}
        if now != seen:
            seen = now
            print(f"   {time.strftime('%H:%M:%S')} summary {run.app.summary.get('n')}: open zones {[z for z, a in now.items() if a]}, "
                  f"stations {run.app.summary.get('est')}, asked {used}", flush=True)
        time.sleep(0.2)
    server.shutdown()


TESTS = {t.__name__: t for t in (config, routes, refusals, cuts, certs, silent, soak, relay)}


def main():
    args = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    args.add_argument("tests", nargs="+", choices=["panel", *TESTS])
    args.add_argument("--host", required=True, help="the board")
    args.add_argument("--port", help="its serial port")
    args.add_argument("--broker", help="the server, as the board sees it")
    args.add_argument("--mqtt-port", type=int, default=8883)
    args.add_argument("--server-name", help="the same server by a name of its certificate")
    args.add_argument("--login")
    args.add_argument("--ca")
    args.add_argument("--container", default="mqtt-bench")
    args.add_argument("--quiet-port", type=int, default=8899)
    args.add_argument("--relay-port", type=int, default=8080)
    args.add_argument("--save")
    args.add_argument("--compare")
    args.add_argument("--hours", type=float, default=4)
    args.add_argument("--zone", type=int, default=1, help="the zone soak opens and closes")
    args.add_argument("--limit", type=int, default=2048, help="bytes of internal RAM that may be lost")
    args.add_argument("--out", default="board_mqtt")
    args = args.parse_args()
    failed, run = [], None
    try:
        for name in args.tests:
            print(f"== {name}", flush=True)
            try:
                if name == "panel":
                    panel(args)
                else:
                    run = run or Run(args)
                    TESTS[name](args, run)
                print(f"PASS {name}", flush=True)
            except Failure as e:
                failed.append(name)
                print(f"FAIL {name}: {e}", flush=True)
    finally:
        if run:
            run.close()
            if run.board and run.board.trouble:
                print("log problems:", run.board.trouble[:10])
    raise SystemExit(bool(failed))


if __name__ == "__main__":
    main()
