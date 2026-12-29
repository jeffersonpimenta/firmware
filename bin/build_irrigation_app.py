#!/usr/bin/env python3

"""Build the publishable folder of the irrigation remote app (PWA) from data/irrigacao.

The connection defaults come from the environment or from data/irrigacao/app/.env (see .env.example there).
IRRIG_MQTT_TLS=nao makes a local build, the only kind that may use ws://.

    python bin/build_irrigation_app.py [--saida DIR] [--servir [PORT] [--rede]]
"""

import argparse
import base64
import functools
import hashlib
import http.server
import json
import os
import re
import shutil
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
WEB = os.path.join(ROOT, "data", "irrigacao")
OUT = os.path.join(ROOT, ".pio", "irrigation-app")
PREFIX = "IRRIG_MQTT_"
KEYS = {"SERVIDOR", "PORTA", "CAMINHO", "TLS"}

# Published path -> source. sw.js, index.html and site-config.js are generated.
COPIED = {
    "gateway/app.js": "gateway/app.js",
    "shared/api.js": "shared/api.js",
    "shared/style.css": "shared/style.css",
    **{
        name: "app/" + name
        for name in (
            "app.css",
            "avisos.js",
            "config.js",
            "extras.js",
            "icons/apple-touch-icon.png",
            "icons/icon-192.png",
            "icons/icon-512.png",
            "icons/maskable-512.png",
            "login.js",
            "manifest.webmanifest",
            "mqtt-transport.js",
            "vendor/mqtt.LICENSE.txt",
            "vendor/mqtt.min.js",
        )
    },
}


def read_env(path):
    values = {}
    with open(path, encoding="utf-8-sig") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            key, sep, value = line.partition("=")
            if not sep:
                raise ValueError(f"linha sem '=' em {path}: {line}")
            values[key.strip()] = value.strip().strip("\"'")
    return values


def is_ipv4(host):
    return bool(re.fullmatch(r"\d{1,3}(\.\d{1,3}){3}", host)) and all(int(n) <= 255 for n in host.split("."))


def is_private(host):
    if host == "localhost":
        return True
    if not is_ipv4(host):
        return False
    a, b = (int(n) for n in host.split(".")[:2])
    return a in (10, 127) or (a, b) == (192, 168) or (a == 172 and 16 <= b <= 31)


def settings(env):
    """Validated connection defaults. Raises ValueError with what to fix."""
    given = {k[len(PREFIX) :]: v for k, v in env.items() if k.startswith(PREFIX)}
    if set(given) - KEYS:
        raise ValueError(f"variável desconhecida: {', '.join(sorted(PREFIX + k for k in set(given) - KEYS))}. Usuário e senha não entram aqui: a página é pública")
    if KEYS - set(given):
        raise ValueError(f"falta {', '.join(sorted(PREFIX + k for k in KEYS - set(given)))}")
    host, port, path, tls = (given[k] for k in ("SERVIDOR", "PORTA", "CAMINHO", "TLS"))
    numeric = re.fullmatch(r"[\d.]+", host)
    if (numeric and not is_ipv4(host)) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9.-]{0,62}", host):
        raise ValueError(f"{PREFIX}SERVIDOR inválido: {host!r}. Use só o nome ou o IPv4, sem https:// nem porta")
    if not re.fullmatch(r"\d{1,5}", port) or not 1 <= int(port) <= 65535:
        raise ValueError(f"{PREFIX}PORTA inválida: {port!r}")
    if not re.fullmatch(r"/[\w./-]*", path, re.ASCII):
        raise ValueError(f"{PREFIX}CAMINHO inválido: {path!r}. O normal é /mqtt")
    if tls not in ("sim", "nao"):
        raise ValueError(f"{PREFIX}TLS deve ser sim ou nao")
    if tls == "nao" and not is_private(host):
        raise ValueError(f"{PREFIX}TLS=nao só vale para localhost ou IP de rede privada; {host} exige TLS")
    return {"servidor": host, "porta": int(port), "caminho": path, "tls": tls == "sim", "local": tls == "nao"}


def csp(site):
    # The person may type another server, so the policy names the scheme and not the host.
    connect = "'self' wss:" + (" ws:" if site["local"] else "")
    return (
        f"default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self' data:; manifest-src 'self'; "
        f"worker-src 'self'; connect-src {connect}; base-uri 'none'; form-action 'none'"
    )


def fill(text, mark, value):
    if text.count(mark) != 1:
        raise ValueError(f"esperava um {mark}")
    return text.replace(mark, value)


def build(site, dst):
    """Write the site into dst, replacing an earlier build. Returns its version."""
    if os.path.isdir(dst) and os.listdir(dst) and not os.path.isfile(os.path.join(dst, "site-config.js")):
        raise ValueError(f"{dst} não está vazia e não é uma montagem anterior")

    def source(path):
        with open(os.path.join(WEB, path), "rb") as f:
            return f.read()

    files = {out: source(src) for out, src in COPIED.items()}
    page = fill(source("app/index.html").decode(), "@CSP@", csp(site)).replace('"../', '"')
    worker = source("app/sw.js").decode()
    digest = hashlib.sha256((json.dumps(site, sort_keys=True) + page + worker).encode())
    for name in sorted(files):
        digest.update(name.encode() + b"\0" + files[name])
    version = digest.hexdigest()[:10]
    files["index.html"] = page.encode()
    files["site-config.js"] = f"window.SITE = {json.dumps({**site, 'versao': version})};\n".encode()

    listed = [
        # "./" and not index.html: some servers redirect it, and a redirected page cannot open offline.
        ["./" if n == "index.html" else n, "sha256-" + base64.b64encode(hashlib.sha256(files[n]).digest()).decode()]
        for n in sorted(files)
        if not n.endswith(".txt")
    ]
    worker = fill(worker, "@VERSAO@", version)
    files["sw.js"] = fill(worker, "/*@ARQUIVOS@*/", ", ".join(json.dumps(x) for x in listed)).encode()

    if os.path.isdir(dst):
        shutil.rmtree(dst)
    for name, data in files.items():
        path = os.path.join(dst, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)
    return version


class Handler(http.server.SimpleHTTPRequestHandler):
    # Windows may map .js to text/plain in the registry, and the browser would refuse it.
    extensions_map = {
        **http.server.SimpleHTTPRequestHandler.extensions_map,
        ".js": "text/javascript",
        ".css": "text/css",
        ".webmanifest": "application/manifest+json",
    }

    def end_headers(self):
        self.send_header("Cache-Control", "no-cache")
        super().end_headers()


def serve(folder, port, lan):
    host = "0.0.0.0" if lan else "127.0.0.1"
    with http.server.ThreadingHTTPServer((host, port), functools.partial(Handler, directory=folder)) as httpd:
        print(f"Aberto em http://localhost:{port}" + (f" e, na rede, em http://IP-deste-PC:{port}" if lan else "") + ". Ctrl+C encerra.", flush=True)
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            pass


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--saida", default=OUT, help="pasta de saída")
    ap.add_argument("--servir", nargs="?", type=int, const=8080, metavar="PORTA", help="serve a pasta neste PC")
    ap.add_argument("--rede", action="store_true", help="com --servir: aceita outros aparelhos da rede")
    args = ap.parse_args()
    env_file = os.path.join(WEB, "app", ".env")
    if not os.path.isfile(env_file):
        env_file += ".example"
    try:
        env = {**read_env(env_file), **{k: v for k, v in os.environ.items() if k.startswith(PREFIX)}}
        site = settings(env)
        version = build(site, os.path.abspath(args.saida))
    except ValueError as e:
        sys.exit(f"ERRO: {e}")
    kind = "LOCAL, não publicar" if site["local"] else "produção"
    url = f"{'wss' if site['tls'] else 'ws'}://{site['servidor']}:{site['porta']}{site['caminho']}"
    print(f"Montagem {version} ({kind}) em {os.path.abspath(args.saida)}\nPadrões de {env_file}: {url}")
    if args.servir:
        serve(os.path.abspath(args.saida), args.servir, args.rede)


if __name__ == "__main__":
    main()
