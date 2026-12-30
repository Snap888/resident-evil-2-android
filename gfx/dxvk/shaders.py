"""Compile DXVK's built-in GLSL shaders to embedded SPIR-V headers (Vulkan 1.1)
and validate them.   shaders.py <prepared dxvk dir>"""
import hashlib, json, os, pathlib, shutil, subprocess, sys
root = pathlib.Path(sys.argv[1]).resolve()
out = root / "generated"
out.mkdir(exist_ok=True)
n = 0
for d in ("src/dxvk/shaders", "src/dxvk/hud/shaders", "src/d3d11/shaders"):
    for sh in sorted((root / d).iterdir()):
        if sh.suffix not in (".comp", ".frag", ".vert", ".geom"):
            continue
        spv = out / (sh.stem + ".spv")
        subprocess.run(["glslangValidator", "--quiet", "--target-env", "vulkan1.1", str(sh), "-o", str(spv)], check=True)
        subprocess.run(["spirv-val", "--target-env", "vulkan1.1", str(spv)], check=True)
        subprocess.run(["glslangValidator", "--quiet", "--target-env", "vulkan1.1", "--vn", sh.stem, str(sh), "-o", str(out / (sh.stem + ".h"))], check=True)
        n += 1

# Optional, offline SPIRV-Cross reflection. This never loads in the game process,
# never rewrites SPIR-V, and never changes the embedded shader headers.
spirv_cross = os.environ.get("SPIRV_CROSS") or shutil.which("spirv-cross")
if spirv_cross:
    report_dir = out / "spirv_reflection"
    report_dir.mkdir(exist_ok=True)
    reflected = 0
    for spv in sorted(out.glob("*.spv")):
        result = subprocess.run(
            [spirv_cross, str(spv), "--reflect"],
            check=True, capture_output=True, text=True)
        # Parse before writing so malformed/incompatible CLI output fails the
        # optional analysis visibly rather than leaving misleading metadata.
        data = json.loads(result.stdout)
        report = {
            "file": spv.name,
            "sha256": hashlib.sha256(spv.read_bytes()).hexdigest(),
            "reflection": data,
        }
        (report_dir / (spv.stem + ".json")).write_text(
            json.dumps(report, indent=2, sort_keys=True) + "\n",
            encoding="utf-8")
        reflected += 1
    print(f"SPIRV-Cross offline reflection: {reflected} built-in shaders; SPIR-V unchanged")
else:
    print("SPIRV-Cross not installed; optional offline reflection skipped")

(out / "SHADERS_SHA256").write_text(
    hashlib.sha256(pathlib.Path(__file__).read_bytes()).hexdigest() + "\\n",
    encoding="utf-8")
print(f"{n} built-in shaders generated and validated for Vulkan 1.1")
