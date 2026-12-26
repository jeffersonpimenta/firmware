#!/usr/bin/env python3

"""Prepare the tree that goes into the LittleFS image, without touching data/ itself.

Leaves out dev/ and hidden files, and replaces the irrigation web assets by their gzip. The device
serves <file>.gz with "Content-Encoding: gzip" when <file> is absent (handleStatic, ContentHandler.cpp).
"""

import gzip
import os
import shutil

GZIP_ROOT = "irrigacao"
GZIP_EXTENSIONS = {".html", ".js", ".css", ".json", ".svg"}


def _skip(name):
    return name == "dev" or name.startswith(".")


def stage(src, dst):
    """Rebuild dst from src. Returns (bytes in the source files, bytes staged)."""
    src, dst = os.path.realpath(src), os.path.realpath(dst)
    if os.path.commonpath([src, dst]) in (src, dst):
        raise ValueError(f"refusing to stage {src} into {dst}")
    if os.path.isdir(dst):
        shutil.rmtree(dst)
    os.makedirs(dst)

    before = after = 0
    for base, dirs, names in os.walk(src):
        dirs[:] = sorted(d for d in dirs if not _skip(d))
        rel = os.path.relpath(base, src)
        out_dir = os.path.normpath(os.path.join(dst, rel))
        os.makedirs(out_dir, exist_ok=True)
        compress_here = rel.split(os.sep)[0] == GZIP_ROOT
        for name in sorted(names):
            if _skip(name):
                continue
            with open(os.path.join(base, name), "rb") as f:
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
