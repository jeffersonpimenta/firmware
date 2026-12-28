"""Days of normal use, watching the heap. IRRIGATION_SIM_HOURS sets the simulated time (default 9)."""
import json
import os

import pytest
from conftest import OUT
from test_smoke import command, pump_farm

pytestmark = pytest.mark.soak
HOURS = int(os.environ.get("IRRIGATION_SIM_HOURS", "9"))
GROWTH_LIMIT = 256  # bytes: two free-running days may differ by a list node, not by a leak


@pytest.mark.parametrize("load", ["idle", "panel", "cycles"])
def test_heap_does_not_grow(make_farm, load):
    farm, gw, st, pump = pump_farm(make_farm)
    farm.step_us = 300_000  # still below the shortest frame; transmit() checks it
    samples = {n.name: [] for n in farm.nodes}
    pages = ["overview", "stations", "zones", "programs", "alerts", "groups/status", "interlocks", "audit", "sensors",
             "acionamento", "export"]
    for hour in range(HOURS):
        if load == "cycles":
            for _ in range(4):
                gw.http("POST", "/api/gateway/groups/command", {"id": 1, "acao": "abrir", "durationS": 300})
                farm.run(800)
        elif load == "panel":
            for _ in range(30):
                for page in pages:
                    gw.http("GET", "/api/gateway/" + page)
                st.http("GET", "/api/node/node")
                farm.run(100)
        farm.run(max(0, 3600 - {"cycles": 3200, "panel": 3600, "idle": 0}[load]))
        for n in farm.nodes:
            samples[n.name].append(dict(n.stat(), hour=hour))
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, f"heap-{load}.json"), "w") as f:
        json.dump(samples, f)
    for name, s in samples.items():
        third = max(1, len(s) // 3)
        # Lowest of each window: what is always held, without the packets that happen to be in flight
        early, late = min(x["heap"] for x in s[third:2 * third]), min(x["heap"] for x in s[2 * third:])
        print(f"{load} {name}: held {late} B, peak {max(x['peak'] for x in s)} B, largest block "
              f"{max(x['largest'] for x in s)} B, stack {s[-1]['stack']} B, module {s[-1]['module']} B, growth {late - early} B")
        assert late - early <= GROWTH_LIMIT, f"{name} holds {late - early} B more after {third} h of {load}"
