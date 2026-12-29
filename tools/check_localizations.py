#!/usr/bin/env python3
"""Validate Android launcher string resources and format placeholders."""
from pathlib import Path
import re
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
RES = ROOT / "android/app/src/main/res"
DEFAULT = RES / "values/strings.xml"
LOCALES = ("values-de", "values-ru")
JAVA = ROOT / "android/app/src/main/java/ch/plum/re2recomp"

def load(path):
    root = ET.parse(path).getroot()
    return {node.attrib["name"]: (node.text or "") for node in root.findall("string")}

def placeholders(value):
    # Android/Java Formatter positional placeholders, including precision and type.
    return sorted(re.findall(r"%(?:\d+\\$)?[-#+ 0,(<]*\\d*(?:\\.\\d+)?[a-zA-Z%]", value))

def main():
    base = load(DEFAULT)
    errors = []
    for locale in LOCALES:
        path = RES / locale / "strings.xml"
        if not path.is_file():
            errors.append(f"{locale}: missing strings.xml")
            continue
        values = load(path)
        missing = sorted(set(base) - set(values))
        extra = sorted(set(values) - set(base))
        if missing: errors.append(f"{locale}: missing keys: {', '.join(missing)}")
        if extra: errors.append(f"{locale}: unknown keys: {', '.join(extra)}")
        for key in sorted(set(base) & set(values)):
            if placeholders(base[key]) != placeholders(values[key]):
                errors.append(f"{locale}: formatter placeholders differ for {key}: {placeholders(base[key])} != {placeholders(values[key])}")
    refs = set()
    for path in JAVA.glob("*.java"):
        refs.update(re.findall(r"R\\.string\\.([A-Za-z0-9_]+)", path.read_text(encoding="utf-8")))
    missing_refs = sorted(refs - set(base))
    if missing_refs: errors.append("Java references missing default strings: " + ", ".join(missing_refs))
    if errors:
        print("\\n".join("ERROR: " + e for e in errors), file=sys.stderr)
        return 1
    print(f"Localization OK: {len(base)} keys; English, German and Russian resources are complete; Java references resolve.")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
