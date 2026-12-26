# AOT compiler diagnostics and runtime seeds

The AOT compiler writes per-function failures to `work/aot_failures.tsv`.
The report is intentionally kept outside `android/app/src/main/assets/aot`, so it is
not packaged into the APK. Each row contains the function VA, failure stage
(`decode` or `compile`), and the error returned by the decoder/compiler.

## Runtime-discovered entry points

The compiler automatically reads `work/runtime_seeds.txt` when the file exists.
A different file can be selected with `--seeds PATH`.

Use an explicit address type on every line:

```text
# Absolute virtual address in the mapped image
va:0x140c212d0

# RVA relative to the image base 0x140000000
rva:0x00c212d0
```

Do not use bare hexadecimal values: logs may print either RVAs or VAs, and
silently guessing could seed an address in the wrong location. Seeds outside
the executable PE code range are ignored with a warning.

The seed targets are added to the AOT worklist and are also scanned for direct
relative CALL targets. Indirect calls are not guessed; they require a runtime
trace or a separately verified seed.

## Example

```sh
mkdir -p work
cat > work/runtime_seeds.txt <<'EOF'
# Replace with addresses verified against the exact re2.exe build.
rva:0x00c212d0
EOF

./build.sh --aot "/path/to/RESIDENT EVIL 2" --jobs 6 --caps 7 --tso 3
```

After the build, inspect:

- `work/aot_failures.tsv` — exact decode/compile failures.
- The AOT compiler log — discovered target counts and compiled/skipped totals.
- `out/ResidentEvil2-Android-AOT-*.apk` — generated APK.

The seed file and diagnostic report are local build artifacts and must not be
committed. The AOT bundle contains generated code only for the user's own
executable; game files and resources remain excluded from the repository.
