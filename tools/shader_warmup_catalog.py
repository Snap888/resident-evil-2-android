#!/usr/bin/env python3
"""Build a safe offline inventory of available SPIR-V warmup inputs.

This tool never creates Vulkan pipeline-cache blobs and never modifies shader
binaries. It inventories validated SPIR-V files so runtime-generated cache
coverage can be compared across builds and devices.
"""
import argparse
import hashlib
import json
import pathlib
import struct
import sys


def inspect(path):
    data = path.read_bytes()
    if len(data) < 20 or len(data) % 4:
        raise ValueError("invalid SPIR-V byte length")
    words = struct.unpack("<" + "I" * (len(data) // 4), data)
    if words[0] != 0x07230203:
        raise ValueError("invalid SPIR-V magic")
    version = words[1]
    bound = words[3]
    if bound <= 0:
        raise ValueError("invalid SPIR-V id bound")
    return {
        "path": path.as_posix(),
        "bytes": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
        "spirv_version": "%d.%d" % ((version >> 16) & 0xff, (version >> 8) & 0xff),
        "id_bound": bound,
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("roots", nargs="+", type=pathlib.Path)
    ap.add_argument("--output", required=True, type=pathlib.Path)
    args = ap.parse_args()
    files = sorted({p.resolve() for root in args.roots if root.exists()
                    for p in root.rglob("*.spv") if p.is_file()})
    records, errors = [], []
    for path in files:
        try:
            records.append(inspect(path))
        except (OSError, ValueError, struct.error) as exc:
            errors.append({"path": str(path), "error": str(exc)})
    payload = {
        "schema": 1,
        "purpose": "offline SPIR-V inventory; not a Vulkan pipeline cache",
        "shader_count": len(records),
        "invalid_count": len(errors),
        "shaders": records,
        "invalid": errors,
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(payload, indent=2, sort_keys=True) + "\n",
                           encoding="utf-8")
    print("SPIR-V inventory: %d valid, %d invalid -> %s" %
          (len(records), len(errors), args.output))
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
