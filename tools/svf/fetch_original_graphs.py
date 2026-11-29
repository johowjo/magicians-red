#!/usr/bin/env python3
"""Fetch selected files from the authors' archived andersengpu source ZIP."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
from urllib.request import Request, urlopen
import zlib


URL = ("https://storage.googleapis.com/google-code-archive-source/v2/"
       "code.google.com/andersengpu/source-archive.zip")
ROOT = "andersengpu/trunk/apps/andersen/"
KINDS = ("nodes", "constraints", "constraints_after_hcd", "hcd",
         "correct_soln_001")
SOURCES = ("main.cpp", "andersen.h", "andersen.cu", "run.sh")


def get_range(start, end):
    request = Request(URL, headers={"Range": f"bytes={start}-{end}"})
    with urlopen(request, timeout=60) as response:
        if response.status != 206:
            raise RuntimeError("archive server did not honor byte range")
        content_range = response.headers.get("Content-Range", "")
        expected = f"bytes {start}-{end}/"
        if not content_range.startswith(expected):
            raise RuntimeError(f"unexpected Content-Range: {content_range}")
        data = response.read()
    if len(data) != end - start + 1:
        raise RuntimeError("incomplete archive range")
    return data


def get_tail():
    request = Request(URL, headers={"Range": "bytes=-1048576"})
    with urlopen(request, timeout=60) as response:
        if response.status != 206:
            raise RuntimeError("archive server did not honor suffix range")
        content_range = response.headers.get("Content-Range", "")
        match = re.fullmatch(r"bytes (\d+)-(\d+)/(\d+)", content_range)
        if not match:
            raise RuntimeError(f"unexpected Content-Range: {content_range}")
        start, end, total = map(int, match.groups())
        data = response.read()
    if len(data) != end - start + 1 or end + 1 != total:
        raise RuntimeError("incomplete archive index")
    return data, total


def indexed_files(tail):
    entries = {}
    cursor = 0
    while (cursor := tail.find(b"PK\x01\x02", cursor)) >= 0:
        if cursor + 46 > len(tail):
            break
        method = struct.unpack_from("<H", tail, cursor + 10)[0]
        crc, compressed, size = struct.unpack_from("<III", tail, cursor + 16)
        name_len, extra_len, comment_len = struct.unpack_from(
            "<HHH", tail, cursor + 28)
        offset = struct.unpack_from("<I", tail, cursor + 42)[0]
        end = cursor + 46 + name_len + extra_len + comment_len
        if end > len(tail):
            break
        name = tail[cursor + 46:cursor + 46 + name_len].decode("utf-8")
        entries[name] = (method, crc, compressed, size, offset)
        cursor = end
    return entries


def fetch_entry(entry):
    method, crc, compressed, size, offset = entry
    header = get_range(offset, offset + 29)
    if header[:4] != b"PK\x03\x04":
        raise RuntimeError("invalid local ZIP header")
    name_len, extra_len = struct.unpack_from("<HH", header, 26)
    start = offset + 30 + name_len + extra_len
    raw = get_range(start, start + compressed - 1)
    if method == 8:
        data = zlib.decompress(raw, -15)
    elif method == 0:
        data = raw
    else:
        raise RuntimeError(f"unsupported ZIP compression method {method}")
    if len(data) != size or zlib.crc32(data) != crc:
        raise RuntimeError("ZIP entry size or CRC mismatch")
    return data


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("output", type=Path)
    parser.add_argument("--manifest", type=Path)
    parser.add_argument("--programs", nargs="+", default=["vim", "python"],
                        help="archive graph prefixes to fetch")
    args = parser.parse_args()
    for program in args.programs:
        if not re.fullmatch(r"[a-z][a-z0-9]*", program):
            parser.error(f"invalid graph prefix: {program!r}")
    names = [f"input/{program}_{kind}.txt.gz"
             for program in args.programs for kind in KINDS] + list(SOURCES)
    args.output.mkdir(parents=True, exist_ok=True)
    tail, archive_bytes = get_tail()
    entries = indexed_files(tail)
    manifest = {"archive_url": URL, "archive_bytes": archive_bytes,
                "files": {}}
    for name in names:
        full_name = ROOT + name
        if full_name not in entries:
            raise RuntimeError(f"missing ZIP index entry: {full_name}")
        data = fetch_entry(entries[full_name])
        target = args.output / name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
        manifest["files"][name] = {"bytes": len(data),
                                    "sha256": hashlib.sha256(data).hexdigest(),
                                    "zip_crc32": f"{zlib.crc32(data):08x}"}
        print(f"{name}: {len(data)} bytes")
    manifest_path = args.manifest or args.output / "manifest.json"
    manifest_path.parent.mkdir(parents=True, exist_ok=True)
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n")


if __name__ == "__main__":
    main()
