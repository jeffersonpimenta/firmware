"""Hours of web panel and commands on a real gateway, watching its internal RAM in the serial log.

    python board_soak.py --port COM5 --hours 5 --out soak.csv

The PC must be on the Wi-Fi of the board. Firmware: env irrigation_s3_bench (logs its memory every minute). Needs pyserial.
"""
import argparse
import csv
import json
import re
import threading
import time
import urllib.error
import urllib.request

GATEWAY = 1
PAGES = ["/irrigacao/index.html", "/irrigacao/gateway/index.html", "/irrigacao/gateway/app.js", "/irrigacao/shared/style.css"]
APIS = ["overview", "stations", "zones", "programs", "alerts", "groups/status", "interlocks", "audit", "sensors",
        "acionamento", "export", "time", "weather"]
GROUP = {"id": 0, "nome": "Bancada", "bombaZoneId": 3, "zonas": [1, 2], "minOpen": 1, "maxOpen": 2, "transicao": 0,
         "overlapS": 5, "startAfterOpenS": 5, "stopBeforeCloseS": 5, "minRunMin": 0, "maxStartsHour": 0}
MEMORY = re.compile(r"Irrigation memory: heap free=(\d+) min=(\d+) largest=(\d+), loop stack min free=(\d+)")
TROUBLE = re.compile(r"rst:0x|Guru Meditation|abort\(\)|Backtrace|Stack canary|assert failed|out of memory|pool exhausted", re.I)


def setup(http, node):
    """Two valves and a pump on the gateway's own pins."""
    for zid, tipo, index in ((1, 0, 0), (2, 0, 1), (3, 1, 0)):
        status, data = http("POST", "/api/gateway/zones", {"id": zid, "name": f"Z{zid}", "node": node, "tipo": tipo,
                                                          "index": index, "maxMin": 30, "padraoMin": 5})
        assert status == 200, (status, data)
    status, data = http("GET", "/api/gateway/groups", None)
    if not data:
        status, data = http("POST", "/api/gateway/groups", GROUP)
        assert status == 200, (status, data)


def round_of_use(http, n):
    """What an operator does in a minute. Returns [(request, status)] of the answers that were not expected."""
    bad = []

    def ask(method, url, body=None, allowed=(200,)):
        status, _ = http(method, url, body)
        if status not in allowed:
            bad.append((f"{method} {url}", status))

    for api in APIS:
        ask("GET", "/api/gateway/" + api)
    ask("GET", "/api/node/node")
    ask("POST", "/api/gateway/groups/command", {"id": 1, "acao": "abrir" if n % 4 < 2 else "fechar", "durationS": 120},
        (200, 400, 409))
    if n % 5 == 0:
        ask("POST", "/api/gateway/zones", {"id": 4, "name": f"Zona {n}", "node": 0x10000001, "tipo": 0, "index": 0, "maxMin": 30,
                                          "padraoMin": 5}, (200, 400))
        ask("POST", "/api/gateway/zones", b'{"id":', (400,))
    return bad


def board_http(host):
    def http(method, url, body=None):
        data = body if isinstance(body, bytes) or body is None else json.dumps(body, ensure_ascii=False).encode()
        request = urllib.request.Request(f"http://{host}{url}", data=data, method=method)
        try:
            with urllib.request.urlopen(request, timeout=15) as answer:
                status, raw = answer.status, answer.read()
        except urllib.error.HTTPError as e:
            status, raw = e.code, e.read()
        except OSError:
            return 0, b""
        try:
            return status, json.loads(raw)
        except ValueError:
            return status, raw

    return http


def verdict(samples, limit):
    """Lowest free RAM of the middle third against the last one: a leak keeps going down."""
    third = max(1, len(samples) // 3)
    early, late = min(s[1] for s in samples[third:2 * third]), min(s[1] for s in samples[2 * third:])
    print(f"internal RAM free: {late} B now, {min(s[2] for s in samples)} B at the worst moment, "
          f"largest block {min(s[3] for s in samples)} B, change {late - early} B")
    return early - late <= limit


def main():
    import serial

    args = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    args.add_argument("--port", required=True)
    args.add_argument("--host", default="192.168.4.1")
    args.add_argument("--hours", type=float, default=5)
    args.add_argument("--out", default="soak.csv")
    args.add_argument("--limit", type=int, default=2048, help="bytes of free RAM that may be lost")
    args = args.parse_args()

    samples, trouble, start = [], [], time.time()
    stop = threading.Event()

    def listen():
        link = None
        with open(args.out, "w", newline="") as table, open(args.out + ".log", "w", encoding="utf-8") as log:
            rows = csv.writer(table)
            rows.writerow(["s", "free", "min_free", "largest", "stack_free"])
            while not stop.is_set():
                try:
                    link = link or serial.Serial(args.port, 115200, timeout=1)
                    line = link.readline().decode(errors="replace").strip()
                except serial.SerialException:  # the USB port goes away when the board restarts
                    link = None
                    time.sleep(1)
                    continue
                if not line:
                    continue
                now = int(time.time() - start)
                log.write(f"{now} {line}\n")
                if TROUBLE.search(line):
                    trouble.append((now, line))
                    print("!!", now, line)
                found = MEMORY.search(line)
                if found:
                    samples.append((now, *map(int, found.groups())))
                    rows.writerow(samples[-1])
                    table.flush()
                    log.flush()

    listener = threading.Thread(target=listen)
    listener.start()
    http, refused, n = board_http(args.host), [], 0
    try:
        status, state = http("GET", "/api/node/node")
        assert status == 200, "the panel does not answer: is the PC on the Wi-Fi of the board?"
        if not state["provisioned"]:
            http("POST", "/api/node/provision", {"role": GATEWAY, "farmName": "Bancada S3"})
            print("made a gateway, restarting: join its Wi-Fi again if the PC does not")
            time.sleep(40)
        for _ in range(60):
            status, overview = http("GET", "/api/gateway/overview")
            if status == 200:
                break
            time.sleep(5)
        setup(http, overview["selfNode"])
        while time.time() - start < args.hours * 3600:
            began = time.time()
            refused += [(int(began - start), *b) for b in round_of_use(http, n)]
            if n % 10 == 0:
                for page in PAGES:
                    http("GET", page)
                print(f"{(began - start) / 3600:.2f} h, round {n}, RAM {samples[-1][1:] if samples else '-'}, "
                      f"{len(refused)} bad answers, {len(trouble)} log problems", flush=True)
            n += 1
            time.sleep(max(0, 20 - (time.time() - began)))
    finally:
        http("POST", "/api/gateway/command", {"kind": "close_all", "zoneId": 0, "durationS": 0})
        stop.set()
        listener.join()
    print(f"{n} rounds, bad answers: {refused[:20]}, log problems: {trouble[:20]}")
    ok = len(samples) >= 6 and verdict(samples, args.limit) and not trouble and len(refused) <= n / 100
    print("PASS" if ok else "FAIL")
    raise SystemExit(not ok)


if __name__ == "__main__":
    main()
