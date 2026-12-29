#!/usr/bin/env python3

"""Tests for bin/stage_web_assets.py (what goes into the LittleFS image)."""

import gzip
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from stage_web_assets import stage

REPO_DATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "data")


def tree(root):
    """Map every file under root, by relative path, to its bytes."""
    out = {}
    for base, _, names in os.walk(root):
        for name in names:
            path = os.path.join(base, name)
            with open(path, "rb") as f:
                out[os.path.relpath(path, root).replace(os.sep, "/")] = f.read()
    return out


class StageTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.src = os.path.join(self._tmp.name, "data")
        self.dst = os.path.join(self._tmp.name, "stage")

    def put(self, path, data):
        full = os.path.join(self.src, path)
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "wb") as f:
            f.write(data)

    def test_assets_are_replaced_by_their_gzip(self):
        body = b"function f(){return 1}\n" * 200
        self.put("irrigacao/gateway/app.js", body)
        stage(self.src, self.dst)
        out = tree(self.dst)
        self.assertEqual(["irrigacao/gateway/app.js.gz"], list(out))
        self.assertEqual(body, gzip.decompress(out["irrigacao/gateway/app.js.gz"]))

    def test_styles_and_scripts_go_inside_the_page(self):
        self.put("irrigacao/shared/style.css", b".hidden{display:none}")
        self.put("irrigacao/a/app.js", b"run()\\1\n")
        self.put("irrigacao/a/other.js", b"unused()" * 50)
        self.put(
            "irrigacao/a/index.html",
            b'<link rel="stylesheet" href="/irrigacao/shared/style.css" />\n'
            b"<script>w('<script src=\"/irrigacao/dev/mock.js\"><\\/script>')</script>\n"
            b'<script src="/irrigacao/a/app.js"></script>\n' + b" " * 200,
        )
        stage(self.src, self.dst)
        out = tree(self.dst)
        self.assertEqual({"irrigacao/a/index.html.gz", "irrigacao/a/other.js.gz"}, set(out))
        page = gzip.decompress(out["irrigacao/a/index.html.gz"])
        self.assertIn(b"<style>\n.hidden{display:none}</style>", page)
        self.assertIn(b"<script>\nrun()\\1\n</script>", page)
        self.assertIn(b"/irrigacao/dev/mock.js", page)

    def test_script_that_would_close_its_tag_is_refused(self):
        self.put("irrigacao/app.js", b"x='</script>'")
        self.put("irrigacao/index.html", b'<script src="/irrigacao/app.js"></script>')
        with self.assertRaises(ValueError):
            stage(self.src, self.dst)

    def test_dev_folder_and_hidden_files_stay_out(self):
        self.put("irrigacao/dev/mock.js", b"x" * 500)
        self.put("irrigacao/gateway/.claude/settings.local.json", b"{}")
        self.put("static/.gitkeep", b"")
        self.put("irrigacao/index.html", b"<html></html>" * 50)
        stage(self.src, self.dst)
        self.assertEqual(["irrigacao/index.html.gz"], list(tree(self.dst)))
        self.assertTrue(os.path.isdir(os.path.join(self.dst, "static")))

    def test_remote_app_stays_out_of_the_flash(self):
        self.put("irrigacao/app/index.html", b"<html></html>" * 50)
        self.put("irrigacao/app/vendor/mqtt.min.js", b"x" * 500)
        self.put("static/app/a.js", b"1")
        stage(self.src, self.dst)
        self.assertEqual(["static/app/a.js"], list(tree(self.dst)))
        self.assertFalse(os.path.exists(os.path.join(self.dst, "irrigacao", "app")))

    def test_other_folders_are_copied_unchanged(self):
        self.put("static/index.html", b"<p>a</p>" * 100)
        self.put("boot/logo.png", b"\x89PNG" * 100)
        stage(self.src, self.dst)
        self.assertEqual(tree(self.src), tree(self.dst))

    def test_file_that_does_not_shrink_is_copied(self):
        self.put("irrigacao/a.js", b"1")
        self.put("irrigacao/b.png", b"\x00" * 1000)
        stage(self.src, self.dst)
        self.assertEqual({"irrigacao/a.js", "irrigacao/b.png"}, set(tree(self.dst)))

    def test_stale_output_is_removed_and_result_is_reproducible(self):
        self.put("irrigacao/a.js", b"abc" * 500)
        self.put("irrigacao/old.js", b"abc" * 500)
        stage(self.src, self.dst)
        first = tree(self.dst)["irrigacao/a.js.gz"]
        os.remove(os.path.join(self.src, "irrigacao/old.js"))
        os.utime(os.path.join(self.src, "irrigacao/a.js"), (1, 1))
        stage(self.src, self.dst)
        self.assertEqual({"irrigacao/a.js.gz": first}, tree(self.dst))

    def test_refuses_to_stage_onto_the_source(self):
        self.put("irrigacao/a.js", b"abc" * 500)
        with self.assertRaises(ValueError):
            stage(self.src, self.src)
        self.assertEqual(["irrigacao/a.js"], list(tree(self.src)))

    def test_real_assets_round_trip_and_originals_are_untouched(self):
        before = tree(REPO_DATA)
        stage(REPO_DATA, self.dst)
        self.assertEqual(before, tree(REPO_DATA))
        out = tree(self.dst)
        pages = {"irrigacao/index.html", "irrigacao/gateway/index.html", "irrigacao/node/index.html"}
        self.assertEqual({p + ".gz" for p in pages}, {p for p in out if p.startswith("irrigacao/")})
        self.assertFalse([p for p in out if "/dev/" in p or "/." in p])
        for path, data in out.items():
            if path.endswith(".gz"):
                self.assertNotIn(b'href="/irrigacao/shared', gzip.decompress(data))
        node = gzip.decompress(out["irrigacao/node/index.html.gz"])
        self.assertIn(before["irrigacao/node/app.js"], node)
        self.assertIn(before["irrigacao/shared/style.css"], node)


if __name__ == "__main__":
    unittest.main()
