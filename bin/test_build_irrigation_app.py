#!/usr/bin/env python3

"""Tests for bin/build_irrigation_app.py (the publishable folder of the irrigation remote app)."""

import base64
import hashlib
import json
import os
import re
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from build_irrigation_app import PREFIX, WEB, build, read_env, settings


def env(**changes):
    values = {"SERVIDOR": "mqtt.fazenda.com.br", "PORTA": "443", "CAMINHO": "/mqtt", "TLS": "sim", **changes}
    return {PREFIX + k: v for k, v in values.items() if v is not None}


class BuildTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dst = os.path.join(tmp.name, "site")

    def read(self, name):
        with open(os.path.join(self.dst, name), "rb") as f:
            return f.read()

    def refused(self, **changes):
        with self.assertRaises(ValueError, msg=str(changes)) as e:
            settings(env(**changes))
        return str(e.exception)

    def test_example_env_is_the_local_test(self):
        site = settings(read_env(os.path.join(WEB, "app", ".env.example")))
        self.assertEqual({"servidor": "localhost", "porta": 9001, "caminho": "/mqtt", "tls": False, "local": True}, site)

    def test_plain_websocket_only_on_private_addresses(self):
        for host in ("localhost", "127.0.0.1", "10.1.2.3", "172.16.0.1", "172.31.255.1", "192.168.0.10"):
            self.assertTrue(settings(env(SERVIDOR=host, TLS="nao"))["local"], host)
        for host in ("mqtt.fazenda.com.br", "8.8.8.8", "172.32.0.1", "192.169.0.1", "10.exemplo.com", "localhost.evil.com"):
            self.assertIn("exige TLS", self.refused(SERVIDOR=host, TLS="nao"))

    def test_server_is_a_name_or_an_ipv4(self):
        for host in ("mqtt.fazenda.com.br", "203.0.113.7"):
            self.assertEqual(host, settings(env(SERVIDOR=host))["servidor"])
        for host in ("", "https://a.b", "a.b/mqtt", "a.b:443", "256.1.1.1", "1.2.3", "::1", "a b"):
            self.refused(SERVIDOR=host)
        self.refused(PORTA="0")
        self.refused(PORTA="99999")
        self.refused(CAMINHO="mqtt")
        self.refused(CAMINHO='/"><script>')
        self.refused(TLS="talvez")
        self.refused(PORTA=None)

    def test_login_never_enters_the_public_file(self):
        for key in ("USUARIO", "SENHA"):
            self.assertIn("pública", self.refused(**{key: "x"}))

    def test_policy_has_no_plain_websocket_in_production(self):
        def policy(**changes):
            build(settings(env(**changes)), self.dst)
            return re.search(r"connect-src ([^;]+);", self.read("index.html").decode())[1]

        self.assertEqual("'self' wss:", policy())
        self.assertEqual("'self' wss:", policy(SERVIDOR="203.0.113.7"))
        self.assertEqual("'self' wss: ws:", policy(SERVIDOR="192.168.0.10", TLS="nao"))
        self.assertNotIn("unsafe", self.read("index.html").decode())

    def test_everything_the_page_uses_is_inside_and_listed_for_offline(self):
        version = build(settings(env()), self.dst)
        page = self.read("index.html").decode()
        used = re.findall(r'(?:src|href)="([^"]+)"', page)
        self.assertIn("gateway/app.js", used)
        self.assertFalse([u for u in used if u.startswith(("/", ".", "http"))])
        self.assertFalse(re.search(r"<script>|<style|style=|\son\w+=", page), "a CSP bloquearia")
        self.assertNotRegex(page + self.read("sw.js").decode(), r"@[A-Z]+@")
        listed = dict(json.loads("[" + re.search(r"FILES = \[(.*)\];", self.read("sw.js").decode())[1] + "]"))
        self.assertLessEqual(set(used), set(listed))
        for path, integrity in listed.items():
            data = self.read("index.html" if path == "./" else path)
            self.assertEqual("sha256-" + base64.b64encode(hashlib.sha256(data).digest()).decode(), integrity)
        for icon in json.loads(self.read("manifest.webmanifest"))["icons"]:
            self.assertIn(icon["src"], listed)
        self.assertIn(version, self.read("sw.js").decode())

    def test_version_follows_the_content(self):
        a = build(settings(env()), self.dst)
        self.assertEqual(a, build(settings(env()), self.dst))
        self.assertNotEqual(a, build(settings(env(PORTA="8443")), self.dst))

    def test_vendor_library_is_the_published_one(self):
        with open(os.path.join(WEB, "app", "vendor", "mqtt.min.js"), "rb") as f:
            self.assertEqual("c73b6adefa3f04e50f779a02c8b472d206f5387cd6244a55b71052e9e9134a5e", hashlib.sha256(f.read().replace(b"\r\n", b"\n")).hexdigest(), "mqtt@5.18.1, dist/mqtt.min.js")

    def test_does_not_erase_a_folder_it_did_not_make(self):
        os.makedirs(self.dst)
        with open(os.path.join(self.dst, "fotos.txt"), "w", encoding="utf-8") as f:
            f.write("x")
        with self.assertRaises(ValueError):
            build(settings(env()), self.dst)
        self.assertEqual(["fotos.txt"], os.listdir(self.dst))


if __name__ == "__main__":
    unittest.main()
