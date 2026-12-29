import os

import pytest
from farm import build_farm

OUT = os.environ.get("IRRIGATION_SIM_OUT", "/tmp/irrigation-sim")


@pytest.fixture
def make_farm(request):
    """Builds paired farms and powers them off at the end. Logs stay in <out>/<test>/<node>.log."""
    farms = []

    def make(stations=1, **kw):
        name = request.node.name.replace("[", "-").replace("]", "")
        farms.append(build_farm(os.path.join(OUT, f"{name}-{len(farms)}"), stations, **kw))
        return farms[-1]

    yield make
    for f in farms:
        f.__exit__()


def pytest_configure(config):
    config.addinivalue_line("markers", "smoke: happy path, minutes")
    config.addinivalue_line("markers", "stress: bad radio, power cuts, bursts")
    config.addinivalue_line("markers", "soak: simulated days, on demand")
