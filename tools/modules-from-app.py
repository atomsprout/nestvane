#!/usr/bin/env python3
"""Reads the table of translated code back out of a built app's main program.

usage: modules-from-app.py <the app's main program> <modules.c to write> <addresses to write>
tools/build-native-code.py writes modules.c next to the translations and compiles it into the app. With
the translations of a release (its NestvaneCode*.framework) and this file made again, the app can be
built without translating anything (tools/restore-build-from-ipa.sh). The addresses are written one
translation a line, "<content key> <copy> <address>", for giving files the same addresses again.
"""
import re, struct, subprocess, sys
binary, out_modules, out_addresses = sys.argv[1:4]
data = open(binary, "rb").read()
# segments
segments, offset = [], 32
ncmds, = struct.unpack_from("<I", data, 16)
for _ in range(ncmds):
    cmd, size = struct.unpack_from("<II", data, offset)
    if cmd == 0x19:
        vmaddr, vmsize, fileoff, filesize = struct.unpack_from("<QQQQ", data, offset + 24)
        segments.append((vmaddr, vmsize, fileoff))
    offset += size
def at(address):
    for vmaddr, vmsize, fileoff in segments:
        if vmaddr <= address < vmaddr + vmsize:
            return address - vmaddr + fileoff
    raise SystemExit("unmapped %x" % address)
symbols = subprocess.run(["nm", binary], capture_output=True, text=True).stdout
table = int(re.search(r"^(\w+) \w _nestvane_native_modules$", symbols, re.M).group(1), 16)
count_at = int(re.search(r"^(\w+) \w _nestvane_native_module_count$", symbols, re.M).group(1), 16)
count, = struct.unpack_from("<i", data, at(count_at))
fixups = {}
for line in subprocess.run(["xcrun", "dyld_info", "-fixups", binary], capture_output=True, text=True).stdout.splitlines():
    fields = line.split()
    if len(fields) >= 5 and fields[3] in ("bind", "rebase"):
        fixups[int(fields[2], 16)] = (fields[3], fields[4])
lines = ["#include <stdint.h>",
         "struct NativeModule { uint64_t key, size; const uint64_t* info; uint64_t base; const char* name; };"]
rows, addresses = [], []
for index in range(count):
    entry = table + index * 40
    key, size, _, base, _ = struct.unpack_from("<QQQQQ", data, at(entry))
    kind, symbol = fixups[entry + 16]
    assert kind == "bind", (index, kind)
    symbol = symbol.split("/_", 1)[1]
    kind, target = fixups[entry + 32]
    assert kind == "rebase"
    start = at(int(target, 16))
    name = data[start:data.index(b"\0", start)].decode()
    assert symbol.startswith("guest_module_m%016x_" % key), (symbol, key)
    rows.append((key, size, symbol, base, name))
    copy = symbol.rsplit("_", 1)[1]
    if copy != "x":
        addresses.append((key, int(copy), base))
lines += ["extern const uint64_t %s[];" % row[2] for row in rows]
lines.append("const struct NativeModule nestvane_native_modules[] = {")
lines += ['    {0x%xull, %d, %s, 0x%xull, "%s"},' % row for row in rows]
lines += ["};", "const int nestvane_native_module_count = %d;" % len(rows)]
open(out_modules, "w").write("\n".join(lines) + "\n")
open(out_addresses, "w").write("".join("%016x %d %x\n" % a for a in sorted(addresses, key=lambda a: a[2])))
print(len(rows), "modules")
