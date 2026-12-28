# RE2 unpacked resource cache

This is a decoded loose-resource cache builder for the Steam RE2 (non-RT) PAK layout.

## Build the cache

From Ubuntu/Termux with the .NET 8 SDK:

```bash
./tools/build_re2_unpacked_cache.sh \
  --source "/mnt/sdcard/Download/RESIDENT EVIL 2" \
  --cache "$HOME/re2-native-cache/unpacked"
```

The script downloads only the public `RE2_STM_Release.list` path dictionary. It reads the original PAK files in place through the cross-platform `IntelOrca.Biohazard.REE` library and writes decoded resource payloads under the cache directory. It does not copy PAK archives. Re-running with the same source fingerprint skips extraction. Use `--force` to rebuild.

The library's `RePakCollection` layers the base PAK, patch PAKs and DLC PAKs and returns the winning entry for a known path. This means the extracted cache is a merged view, not one redundant copy per archive. Unknown/unlisted hash entries are reported as missing from the path dictionary and cannot be extracted by path.

## Important runtime status

**This builder does not yet make the game run from the loose cache.** The current Android runtime opens PAK archives and the RE Engine resolves entry hashes internally. The existing file API hook only redirects whole archive paths; it does not intercept RE Engine entry lookup/decompression. The executable analysis in `RE2_ENGINE_RESOURCE_MAP.md` has not established a safe native hook ABI for that boundary.

Do not rename or delete the original PAK files. Do not enable a loose-cache-only mode until the Android runtime has a verified hash-to-loose-file lookup and patch/DLC precedence implementation. This builder is the decoded-cache generation stage; runtime substitution is a separate integration stage.

## Space use

Decoded resources may occupy more or less space than the compressed PAK set. The original PAKs are not duplicated by this process. The cache is written only to the explicit `--cache` path. Keep enough free space for extracted data.
