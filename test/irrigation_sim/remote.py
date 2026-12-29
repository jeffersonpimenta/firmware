"""The MQTT server of a farm and the apps that use it, on the simulated clock.

It stands for Mosquitto and the network. What Mosquitto itself does (logins, separation between farms) is tested against the
real one in deploy/irrigacao/teste; here the subject is what the gateway does with what reaches it.
"""
import itertools
import json

from farm import EPOCH0, US

LAG_US = 150_000
ONLINE, BAD_LOGIN, NO_SERVER, LOST = 4, 5, 6, 8  # MqttLink::State
LOGIN = {"servidor": "mqtt.exemplo.com.br", "porta": 8883, "usuario": "sitio", "senha": "segredo-da-fazenda"}


class Server:
    def __init__(self, gateway):
        self.gw, self.farm = gateway, gateway.farm
        self.up = True  # reachable
        self.online = False
        self.session = ""
        self.sessions = itertools.count(0xA0000001)
        self.asked = None  # login of the last connection the gateway wants
        self.summary = None  # retained
        self.summaries = []  # (t, summary)
        self.answers = {}  # (cid, id) -> [answer, ...]
        self.ids = itertools.count(1)
        gateway.server = self

    # --- the gateway side ---
    def heard(self, kind, t, rest):
        if kind == "N":
            self.asked = None if rest == "-" else rest.split(" ")
            self.online = False
            if self.asked:
                self.connect(t)
            return
        topic, cid, data = rest.split(" ")
        assert self.online, "the gateway published without a connection"
        m = json.loads(bytes.fromhex(data))
        assert m["v"] == 1 and len(data) // 2 <= 40960 - 128, "message above max_packet_size"
        if topic == "S":
            self.summary = m
            self.summaries.append((t, m))
        else:
            self.answers.setdefault((cid, m["id"]), []).append(m)

    def connect(self, t):
        host, port, user, password = self.asked
        if not self.up:
            return self.gw.post(t + LAG_US, "N", f"{NO_SERVER} 0")
        if [user, password] != [LOGIN["usuario"], LOGIN["senha"]]:
            return self.gw.post(t + LAG_US, "N", f"{BAD_LOGIN} 0")
        self.session, self.online = f"{next(self.sessions):08x}", True
        self.gw.post(t + LAG_US, "N", f"{ONLINE} {self.session}")

    def lost(self):
        """The gateway went off or is restarting."""
        self.online = False
        self.asked = None

    def fall(self):
        self.up = self.online = False
        self.gw.post(self.farm.now, "N", f"{LOST} 0")

    def rise(self):
        self.up = True
        if self.asked:
            self.connect(self.farm.now)

    # --- the app side ---
    def post(self, method, route, body=None, cid="c0c0c0c0c0c0c0c0", **change):
        """Sends one request, with any field replaced or (None) left out. Returns the key of its answer."""
        m = {"v": 1, "id": f"{next(self.ids):08x}", "s": self.session, "m": method, "r": route}
        if method == "POST":
            m.update(t=EPOCH0 + self.farm.now // US, b=body or {})
        m = {k: v for k, v in {**m, **change}.items() if v is not None}
        self.gw.post(self.farm.now + LAG_US, "M", f"{cid} {json.dumps(m, ensure_ascii=False).encode().hex()}")
        return cid, m["id"]

    def ask(self, method, route, body=None, **change):
        """(status, body) of one request, answered exactly once."""
        key = self.post(method, route, body, **change)
        before = len(self.answers.get(key, []))
        self.farm.until(lambda: len(self.answers.get(key, [])) > before, 15, f"the answer to {method} {route}", poll=0.05)
        assert len(self.answers[key]) == before + 1
        return self.answers[key][-1]["st"], self.answers[key][-1].get("b")

    def ok(self, method, route, body=None):
        status, data = self.ask(method, route, body)
        assert status == 200, f"{method} {route} {body}: {status} {data}"
        return data

    def zone(self, zid):
        """(open, seconds left) of a zone in the last summary."""
        for z in (self.summary or {}).get("zonas", []):
            if z["id"] == zid:
                return bool(z["a"]), z["r"]
        return False, 0

    def state(self):
        return self.gw.ok("GET", "/api/gateway/mqtt")["estado"]


def connect(gateway, **login):
    """Types the login on the panel of the gateway, as the farmer does, and waits for the connection."""
    server = gateway.server or Server(gateway)
    gateway.ok("POST", "/api/gateway/mqtt", {"ativo": True, **LOGIN, **login})
    if not login:
        gateway.farm.until(lambda: server.online and server.summary and server.summary["sessao"] == server.session, 60,
                           "the remote access to connect")
    return server
