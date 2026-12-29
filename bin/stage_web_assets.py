#!/usr/bin/env python3

"""Prepare the tree that goes into the LittleFS image, without touching data/ itself.

Leaves out dev/, the remote app (irrigacao/app, published on a web site) and hidden files, and replaces the irrigation web assets by their gzip. The device
serves <file>.gz with "Content-Encoding: gzip" when <file> is absent (handleStatic, ContentHandler.cpp).

Styles and scripts go inside the pages that use them: over a weak link a page that lost its style sheet showed
its hidden parts, the first-boot role buttons included. In one file it arrives whole or not at all.
"""

import gzip
import os
import re
import shutil

GZIP_ROOT = "irrigacao"
GZIP_EXTENSIONS = {".html", ".js", ".css", ".json", ".svg"}


ASSET = re.compile(rb'<link rel="stylesheet" href="/([^"]+)" ?/?>|<script src="/([^"]+)"></script>')


def _inline(page, src, used):
    """The page with its style sheets and scripts inside. Adds their paths to used."""

    def put(match):
        tag = b"style" if match[1] else b"script"
        path = os.path.normpath(os.path.join(src, (match[1] or match[2]).decode()))
        with open(path, "rb") as f:
            body = f.read()
        if b"</" + tag in body.lower():
            raise ValueError(f"{path} would end its own <{tag.decode()}>")
        used.add(path)
        return b"<" + tag + b">\n" + body + b"</" + tag + b">"

    return ASSET.sub(put, page)


def _skip(name):
    return name == "dev" or name.startswith(".")


def _keep_dirs(src, base, dirs):
    app = os.path.join(src, GZIP_ROOT, "app")
    return sorted(d for d in dirs if not _skip(d) and os.path.join(base, d) != app)


def stage(src, dst):
    """Rebuild dst from src. Returns (bytes in the source files, bytes staged)."""
    src, dst = os.path.realpath(src), os.path.realpath(dst)
    if os.path.commonpath([src, dst]) in (src, dst):
        raise ValueError(f"refusing to stage {src} into {dst}")
    if os.path.isdir(dst):
        shutil.rmtree(dst)
    os.makedirs(dst)

    pages, inlined = {}, set()
    for base, dirs, names in os.walk(os.path.join(src, GZIP_ROOT)):
        dirs[:] = _keep_dirs(src, base, dirs)
        for name in names:
            if name.endswith(".html") and not _skip(name):
                path = os.path.join(base, name)
                with open(path, "rb") as f:
                    pages[path] = _inline(f.read(), src, inlined)

    before = after = 0
    for base, dirs, names in os.walk(src):
        dirs[:] = _keep_dirs(src, base, dirs)
        rel = os.path.relpath(base, src)
        out_dir = os.path.normpath(os.path.join(dst, rel))
        os.makedirs(out_dir, exist_ok=True)
        compress_here = rel.split(os.sep)[0] == GZIP_ROOT
        for name in sorted(names):
            if _skip(name):
                continue
            path = os.path.join(base, name)
            if path in inlined:
                continue
            data = pages.get(path)
            if data is None:
                with open(path, "rb") as f:
                    data = f.read()
            out_name, out = name, data
            if compress_here and os.path.splitext(name)[1] in GZIP_EXTENSIONS:
                packed = gzip.compress(data, compresslevel=9, mtime=0)
                if len(packed) < len(data):
                    out_name, out = name + ".gz", packed
            with open(os.path.join(out_dir, out_name), "wb") as f:
                f.write(out)
            before += len(data)
            after += len(out)
    return before, after
