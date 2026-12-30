#!/usr/bin/env python3
"""Small host-side regression test for shader_warmup_catalog."""
import importlib.util
import pathlib
import struct
import tempfile

spec = importlib.util.spec_from_file_location(
    "shader_warmup_catalog", pathlib.Path(__file__).with_name("shader_warmup_catalog.py"))
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)

with tempfile.TemporaryDirectory() as tmp:
    root = pathlib.Path(tmp)
    valid = root / "valid.spv"
    valid.write_bytes(struct.pack("<5I", 0x07230203, 0x00010300, 0, 1, 0))
    result = module.inspect(valid)
    assert result["bytes"] == 20
    assert result["spirv_version"] == "1.3"
    invalid = root / "invalid.spv"
    invalid.write_bytes(b"not spirv")
    try:
        module.inspect(invalid)
    except ValueError:
        pass
    else:
        raise AssertionError("malformed SPIR-V was accepted")
print("shader warmup catalog tests: PASS")
