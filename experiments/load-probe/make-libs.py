#!/usr/bin/env python3
"""Writes the probe's test libraries into the directory given: a small one and one of N MiB of code
(one function at the start of every 16 KiB page), unsigned; run.sh signs copies of them in different ways."""
import os, subprocess, sys

out, mib = sys.argv[1], int(sys.argv[2])
os.makedirs(out, exist_ok=True)

def build(name, assembly):
    source = os.path.join(out, name + ".s")
    with open(source, "w") as f:
        f.write(assembly)
    subprocess.run(["xcrun", "-sdk", "iphoneos", "clang", "-target", "arm64-apple-ios17.0", "-dynamiclib",
                    "-install_name", "@rpath/" + name + ".dylib", "-o", os.path.join(out, name + ".dylib"), source],
                   check=True)

build("small", """
    .text
    .globl _probe_value
    .p2align 2
_probe_value:
    mov w0, #42
    ret
""")

pages = mib * 64
lines = ["    .text", "    .globl _probe_value", "    .p2align 14", "_probe_value:", "    mov w0, #7", "    ret"]
for i in range(pages):
    lines += ["    .p2align 14", f"page{i}:", f"    mov w0, #{i % 4096}", "    ret", "    .fill 4000, 4, 0xd503201f"]
lines += ["    .section __DATA,__const", "    .globl _probe_pages", "    .p2align 3", "_probe_pages:"]
lines += [f"    .quad page{i}" for i in range(pages)]
lines += ["    .globl _probe_page_count", "    .p2align 2", "_probe_page_count:", f"    .long {pages}", ""]
build("big", "\n".join(lines))
