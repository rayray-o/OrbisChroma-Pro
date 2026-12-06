#!/usr/bin/env python3
"""Small structural verifier for the OpenOrbis-generated PS4 library SELF."""

from __future__ import annotations

import hashlib
import pathlib
import sys


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: verify_prx.py path/to/OrbisChromaPro.prx", file=sys.stderr)
        return 2

    path = pathlib.Path(sys.argv[1])
    if not path.is_file():
        print(f"ERROR: missing PRX: {path}", file=sys.stderr)
        return 1

    data = path.read_bytes()
    if len(data) < 4096:
        print(f"ERROR: PRX is unexpectedly small ({len(data)} bytes)", file=sys.stderr)
        return 1
    # create-fself's output in the successful Run #17 artifact starts with
    # the PS4 SELF magic 4f 15 3d 1d.
    if data[:4] != bytes.fromhex("4f153d1d"):
        print(f"ERROR: unexpected SELF header: {data[:4].hex()}", file=sys.stderr)
        return 1

    for marker in (b"OrbisChromaPro", b"libScePad.sprx", b"scePadSetLightBar"):
        if marker not in data:
            print(f"ERROR: expected marker missing from PRX: {marker.decode()}", file=sys.stderr)
            return 1

    digest = hashlib.sha256(data).hexdigest()
    print(f"PRX structural verification: PASS")
    print(f"File: {path.name}")
    print(f"Size: {len(data)} bytes")
    print(f"SHA-256: {digest}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
