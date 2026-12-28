# RE2 native resource cache (Android ARM64)

This branch starts the PAK-cache migration. The Termux/Ubuntu ARM64 builder is
`tools/build_re2_pak_cache.sh`.

## Build the archive cache on-device

Use fast internal storage for the cache. Keep the original game directory
unchanged during cache creation.

```bash
chmod +x tools/build_re2_pak_cache.sh
tools/build_re2_pak_cache.sh \
  --source "/path/to/RESIDENT EVIL 2 BIOHAZARD RE2" \
  --cache "$HOME/re2-native-cache/offline"
```

Verify it later:

```bash
tools/build_re2_pak_cache.sh \
  --source "/path/to/RESIDENT EVIL 2 BIOHAZARD RE2" \
  --cache "$HOME/re2-native-cache" \
  --verify-only
```

The script uses only Python's standard library, scans recursively for every
`.pak` file (base chunks, patch archives and DLC archives), copies each
archive byte-for-byte, verifies SHA-256, atomically publishes each completed
file, and writes `manifest.json`. It can be rerun; already verified archives
are reused. Interrupted temporary files use the `.partial` suffix and are
never treated as valid cache entries.

## Important implementation boundary

The current builder creates a **verified PAK mirror**, not decoded individual
RE Engine assets. This is intentional: copying compressed archive bytes does
not change RE Engine's archive format, compression blocks, resource IDs or
offsets. It is a safe first stage and provides an exact archive source that a
native file layer can redirect to.

It does **not** yet make the game independent of the original PAK files. That
requires a runtime-side archive resolver in the Win64 compatibility layer:
all archive opens, metadata queries, random-access reads, overlapped I/O,
file-size queries and path enumeration must resolve through the manifest to
the mirrored archive. The resolver must preserve Win32 handle and completion
semantics. The previous eventless-overlapped-read experiment caused crashes
and must not be reintroduced; asynchronous reads are safe only with a real
completion event and correct `GetOverlappedResult` behavior.

Do not delete, rename, or move original PAK files until the native redirector
is implemented and the game has passed cold-start, menu, scene transition,
save/load, patch/DLC precedence, and missing-cache fallback checks. A later
asset-level decoded cache can be added only after the RE Engine PAK decoder
and exact resource serialization requirements are integrated into the native
runtime; blindly extracting/repacking assets is not a compatible substitute.

## Intended runtime design

1. Load and validate the manifest at startup (format, sizes, SHA-256, archive
   precedence).
2. Resolve each original archive path to its mirrored path.
3. Keep original archive-relative offsets and byte contents unchanged.
4. Use a bounded descriptor/metadata cache and asynchronous prefetch; never
   eagerly place multi-gigabyte archives in RAM.
5. On cache miss or invalid entry, fall back to the original PAK and log the
   exact reason.
6. Report cache hit/miss bytes, read latency, queue wait, and fallback counts
   in the existing RE2 profiler log.

The mirror can reduce removable-storage latency when placed on faster internal
storage, but by itself does not remove decompression cost or guarantee higher
FPS. Those gains require the native asset/resource cache and correct runtime
integration.
