#!/usr/bin/env bash
set -Eeuo pipefail

# Resident Evil 2 PAK byte-cache builder for Ubuntu ARM64 under Termux.
# This creates verified, byte-identical archive mirrors; it does NOT unpack or
# transcode RE Engine resources. Runtime redirection is a separate native step.

usage() {
  cat <<'EOF'
Usage:
  build_re2_pak_cache.sh --source /path/to/game --cache /path/to/cache [--verify-only]

Options:
  --source DIR     Game directory containing re_chunk_*.pak / patch / DLC archives
  --cache DIR      Cache destination (prefer fast internal storage)
  --verify-only    Verify cache against source without copying
  -h, --help       Show this help

Requirements: Python 3.9+, standard library only.
EOF
}

SOURCE=""
CACHE=""
VERIFY_ONLY=0
while (($#)); do
  case "$1" in
    --source) SOURCE="${2:?missing source path}"; shift 2 ;;
    --cache) CACHE="${2:?missing cache path}"; shift 2 ;;
    --verify-only) VERIFY_ONLY=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown argument: $1" >&2; usage >&2; exit 2 ;;
  esac
done

[[ -n "$SOURCE" && -n "$CACHE" ]] || { usage >&2; exit 2; }
command -v python3 >/dev/null || { echo "python3 is required" >&2; exit 1; }
python3 - "$SOURCE" "$CACHE" "$VERIFY_ONLY" <<'PY'
import hashlib, json, os, shutil, sys, tempfile, time
from pathlib import Path

source = Path(sys.argv[1]).expanduser().resolve()
cache = Path(sys.argv[2]).expanduser().resolve()
verify_only = sys.argv[3] == "1"
manifest_path = cache / "manifest.json"
chunk_size = 8 * 1024 * 1024

if not source.is_dir():
    raise SystemExit(f"Source directory does not exist: {source}")
if source == cache or source in cache.parents:
    # Cache may be under source, but must never be scanned as input.
    pass
cache.mkdir(parents=True, exist_ok=True)

def inside_cache(p):
    try: p.resolve().relative_to(cache)
    except ValueError: return False
    return True

archives = sorted(p for p in source.rglob("*") if p.is_file() and p.suffix.lower() == ".pak" and not inside_cache(p))
if not archives:
    raise SystemExit("No .pak archives found under source directory")

def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            b = f.read(chunk_size)
            if not b: break
            h.update(b)
    return h.hexdigest()

old = {}
if manifest_path.exists():
    try:
        old = {x["relative_path"]: x for x in json.loads(manifest_path.read_text())["archives"]}
    except Exception:
        print("Existing manifest is invalid; rebuilding its metadata.")

entries = []
total = sum(p.stat().st_size for p in archives)
done = 0
print(f"Found {len(archives)} PAK archives; total {total / (1024**3):.2f} GiB")
print(f"Cache destination: {cache}")

for src in archives:
    rel = src.relative_to(source).as_posix()
    dst = cache / "archives" / rel
    dst.parent.mkdir(parents=True, exist_ok=True)
    size = src.stat().st_size
    src_hash = digest(src)
    valid_existing = False
    if dst.is_file() and dst.stat().st_size == size:
        valid_existing = digest(dst) == src_hash

    if verify_only:
        if not valid_existing:
            raise SystemExit(f"VERIFY FAILED: {rel}")
        print(f"OK {rel}")
    elif not valid_existing:
        fd, tmp_name = tempfile.mkstemp(prefix=dst.name + ".", suffix=".partial", dir=dst.parent)
        os.close(fd)
        tmp = Path(tmp_name)
        try:
            with src.open("rb", buffering=0) as fi, tmp.open("wb", buffering=0) as fo:
                while True:
                    block = fi.read(chunk_size)
                    if not block: break
                    fo.write(block)
            shutil.copystat(src, tmp, follow_symlinks=True)
            copied_hash = digest(tmp)
            if copied_hash != src_hash:
                raise RuntimeError(f"SHA-256 mismatch after copy: {rel}")
            os.replace(tmp, dst)
        finally:
            if tmp.exists(): tmp.unlink()
        print(f"CACHED {rel} ({size / (1024**3):.2f} GiB)")
    else:
        print(f"REUSE  {rel} (already verified)")

    entries.append({
        "relative_path": rel,
        "cache_path": (Path("archives") / rel).as_posix(),
        "size": size,
        "sha256": src_hash,
        "mtime_ns": src.stat().st_mtime_ns
    })
    done += size
    print(f"Progress: {done / (1024**3):.2f}/{total / (1024**3):.2f} GiB")

if not verify_only:
    manifest = {
        "format": "re2-pak-byte-cache-v1",
        "created_unix": int(time.time()),
        "source_root_name": source.name,
        "archive_count": len(entries),
        "total_bytes": sum(x["size"] for x in entries),
        "archives": entries
    }
    tmp_manifest = manifest_path.with_suffix(".json.tmp")
    tmp_manifest.write_text(json.dumps(manifest, indent=2) + "\n")
    os.replace(tmp_manifest, manifest_path)
    print(f"Manifest written: {manifest_path}")

print("SUCCESS: all discovered PAK files are byte-identical in cache.")
print("NOTE: this is an archive mirror, not decompressed resource cache.")
print("Do not delete source PAKs until the Android runtime has been patched")
print("to resolve every archive open/read through this manifest and passes tests.")
PY
