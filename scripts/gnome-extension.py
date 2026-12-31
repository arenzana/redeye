#!/usr/bin/env python3
"""Writes platform/linux/extension_files.c from packaging/gnome: the GNOME Shell extension inside the
program, for the copies that update themselves (the update replaces only the program).

    python3 scripts/gnome-extension.py           after every change to packaging/gnome
    python3 scripts/gnome-extension.py --check   fails when that was forgotten
"""
import json, os, sys

TOP = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
OUT = os.path.join(TOP, "platform", "linux", "extension_files.c")

def c_string(text):
    return "\n".join('    "' + line.replace("\\", "\\\\").replace('"', '\\"') + '\\n"' for line in text.rstrip("\n").split("\n"))

out = "// Written by scripts/gnome-extension.py from packaging/gnome. Do not edit.\n"
for name, var in (("metadata.json", "rl_ext_metadata"), ("extension.js", "rl_ext_code")):
    text = open(os.path.join(TOP, "packaging", "gnome", name), encoding="utf-8").read()
    assert text.isascii(), name + " has to be plain ASCII"
    if name == "metadata.json":
        assert json.loads(text)["version-name"] == "@VERSION@"
    out += "const char %s[] =\n%s;\n" % (var, c_string(text))
if "--check" in sys.argv:
    if open(OUT, encoding="utf-8").read() != out:
        sys.exit("platform/linux/extension_files.c is older than packaging/gnome: run python3 scripts/gnome-extension.py")
else:
    open(OUT, "w", encoding="utf-8").write(out)
    print("wrote platform/linux/extension_files.c")
