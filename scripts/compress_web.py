#!/usr/bin/env python3
"""Compress web UI assets (index.html, style.css, app.js) to .gz for ESP-IDF embedding."""
import gzip
import os
import sys

def main() -> int:
    if len(sys.argv) != 3:
        print("Usage: compress_web.py <src_dir> <out_dir>", file=sys.stderr)
        return 2
    src_dir, out_dir = sys.argv[1], sys.argv[2]
    os.makedirs(out_dir, exist_ok=True)
    for name in ("index.html", "style.css", "app.js"):
        src = os.path.join(src_dir, name)
        dst = os.path.join(out_dir, name + ".gz")
        if not os.path.isfile(src):
            print(f"Missing web asset: {src}", file=sys.stderr)
            return 1
        with open(src, "rb") as f_in:
            raw = f_in.read()
        with open(dst, "wb") as raw_out:
            with gzip.GzipFile(filename="", mode="wb", compresslevel=9, fileobj=raw_out, mtime=0) as f_out:
                f_out.write(raw)
        print(f"[web] {name}: {len(raw)} -> {os.path.getsize(dst)} bytes (.gz)")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
