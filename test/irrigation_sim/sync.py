"""Copies the sources a build needs, leaving files with the same content alone."""
import os
import sys

src, dst = sys.argv[1:]
wanted = set()
for top in ("src", "variants", "bin", "boards", "extra_scripts", "platformio.ini", "version.properties", "userPrefs.jsonc"):
    path = os.path.join(src, top)
    files = [path] if os.path.isfile(path) else [os.path.join(d, f) for d, _, fs in os.walk(path) for f in fs]
    for f in files:
        rel = os.path.relpath(f, src)
        wanted.add(rel)
        with open(f, "rb") as h:
            data = h.read()
        if rel == "platformio.ini":  # a new timestamp on every build would recompile everything
            data = data.replace(b"-DBUILD_EPOCH=$UNIX_TIME", b"#-DBUILD_EPOCH=$UNIX_TIME")
        out = os.path.join(dst, rel)
        if os.path.exists(out):
            with open(out, "rb") as h:
                if h.read() == data:
                    continue
        os.makedirs(os.path.dirname(out), exist_ok=True)
        with open(out, "wb") as h:
            h.write(data)
for d, _, fs in os.walk(os.path.join(dst, "src")):
    for f in fs:
        path = os.path.join(d, f)
        if os.path.relpath(path, dst) not in wanted:
            os.remove(path)
