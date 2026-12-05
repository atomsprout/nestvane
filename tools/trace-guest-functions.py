#!/usr/bin/env python3
"""Names the guest functions a Time Profiler recording's samples fall in, for one translated library.

usage: trace-guest-functions.py <samples.xml> <guest ELF> <guest path> [<from seconds> <to seconds>]

Instruments shows a translated library as one symbol (guest_code_m<key>_<copy>). This maps each sample
whose top frame is in it back to the guest instruction (the lengths table of the translation,
experiments/g0/e3/rewrite.py finish_mapped) and then to a function of the guest ELF: its dynamic symbols
and, where the file has one, the compressed symbol table Android leaves in .gnu_debugdata.

  samples.xml  xcrun xctrace export --input <trace> --output samples.xml \\
                   --xpath '/trace-toc/run[@number="1"]/data/table[@schema="time-profile"]'
  guest ELF    the same file the translation was made from, e.g. pulled from the emulator:
                   adb pull /apex/com.android.art/lib64/libart.so
  guest path   its name in generated/native-code/modules.c, e.g. /com.android.art/lib64/libart.so

The translations are read from generated/native-code/ios/lib; they have to be the ones the recorded app
was built with. Needs llvm-nm and llvm-readelf from the Android NDK, and xz.
"""
import bisect, collections, glob, lzma, os, re, struct, subprocess, sys, tempfile

root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
if len(sys.argv) not in (4, 6):
    sys.exit(__doc__)
samples, elf, guest_path = sys.argv[1:4]
low, high = (float(sys.argv[4]), float(sys.argv[5])) if len(sys.argv) == 6 else (0.0, 1e18)

row = re.search(r'\{0x(\w+)ull, (\d+), guest_module_(\w+), 0x(\w+)ull, "%s"\}' % re.escape(guest_path),
                open(os.path.join(root, "generated/native-code/modules.c")).read())
if not row:
    sys.exit("no translation of %s in modules.c" % guest_path)
name, base = row.group(3), int(row.group(4), 16)
if int(row.group(2)) != os.path.getsize(elf):
    sys.exit("%s is %d bytes, the translated file was %s" % (elf, os.path.getsize(elf), row.group(2)))

# The framework that holds the translation, and the table of how long each instruction's translation is.
for framework in glob.glob(os.path.join(root, "generated/native-code/ios/lib/NestvaneCode*.framework/NestvaneCode*")):
    symbols = subprocess.run(["nm", framework], capture_output=True, text=True).stdout
    info = re.search(r"^(\w+) \w _guest_module_%s$" % name, symbols, re.M)
    if info:
        info = int(info.group(1), 16)
        code = int(re.search(r"^(\w+) \w _guest_code_%s$" % name, symbols, re.M).group(1), 16)
        break
else:
    sys.exit("no framework has guest_module_" + name)
data = open(framework, "rb").read()
segments, offset = [], 32
for _ in range(struct.unpack_from("<I", data, 16)[0]):
    command, size = struct.unpack_from("<II", data, offset)
    if command == 0x19:
        address, length, file_offset = struct.unpack_from("<QQQ", data, offset + 24)
        segments.append((address, length, file_offset))
    offset += size
def at(address):
    return next(address - start + file_offset for start, length, file_offset in segments if start <= address < start + length)
start, end = struct.unpack_from("<QQ", data, at(info))
lengths = None
for line in subprocess.run(["xcrun", "dyld_info", "-fixups", framework], capture_output=True, text=True).stdout.splitlines():
    fields = line.split()
    if len(fields) >= 5 and fields[3] == "rebase" and int(fields[2], 16) == info + 24:
        lengths = int(fields[4], 16)
count = (end - start) // 4
starts = [0]
for length in struct.unpack_from("<%dH" % count, data, at(lengths)):
    starts.append(starts[-1] + length * 4)

# The guest file's functions.
tools = sorted(glob.glob(os.path.expanduser("~/Library/Android/sdk/ndk/*/toolchains/llvm/prebuilt/*/bin")))[-1]
listing = subprocess.run([tools + "/llvm-nm", "-n", "-D", "--defined-only", elf], capture_output=True, text=True).stdout
section = re.search(r"\.gnu_debugdata\s+\w+\s+\w+\s+(\w+)\s+(\w+)",
                    subprocess.run([tools + "/llvm-readelf", "-S", elf], capture_output=True, text=True).stdout)
if section:
    where, size = int(section.group(1), 16), int(section.group(2), 16)
    with tempfile.NamedTemporaryFile() as unpacked:
        unpacked.write(lzma.decompress(open(elf, "rb").read()[where:where + size]))
        unpacked.flush()
        listing += subprocess.run([tools + "/llvm-nm", "-n", "--defined-only", unpacked.name], capture_output=True, text=True).stdout
functions = sorted({(int(fields[0], 16), fields[2]) for fields in map(str.split, listing.splitlines())
                    if len(fields) == 3 and fields[1] in "tTwW"})
addresses = [address for address, _ in functions]

text = open(samples).read()
load = int(re.search(r'name="%s"[^>]*load-addr="(0x\w+)"' % os.path.basename(framework), text).group(1), 16)
frames, traces, times, hits, total = {}, {}, {}, collections.Counter(), 0
for sample in text.split("<row>")[1:]:
    for frame in re.finditer(r'<frame id="(\d+)" name="([^"]*)" addr="(0x\w+)"', sample):
        frames[frame.group(1)] = (frame.group(2), int(frame.group(3), 16))
    time = re.search(r'<sample-time id="(\d+)"[^>]*>(\d+)<', sample)
    if time:
        times[time.group(1)] = when = int(time.group(2)) / 1e9
    else:
        when = times[re.search(r'<sample-time ref="(\d+)"', sample).group(1)]
    top = re.search(r'<tagged-backtrace id="(\d+)"[^>]*><frame (?:id|ref)="(\d+)"', sample)
    if top:
        traces[top.group(1)] = frame = top.group(2)
    else:
        again = re.search(r'<tagged-backtrace ref="(\d+)"', sample)
        frame = traces.get(again.group(1)) if again else None
    if frame is None or not low <= when < high:
        continue
    total += 1
    symbol, address = frames.get(frame, ("", 0))
    if symbol != "guest_code_" + name:
        continue
    guest = start + (bisect.bisect_right(starts, address - load - code) - 1) * 4 - base
    index = bisect.bisect_right(addresses, guest) - 1
    hits[functions[index][1] if index >= 0 else "?"] += 1

inside = sum(hits.values())
print("%d samples, %d (%.1f%%) in %s" % (total, inside, 100 * inside / max(total, 1), guest_path))
top = hits.most_common(40)
readable = subprocess.run(["c++filt"], input="\n".join(symbol for symbol, _ in top), capture_output=True, text=True).stdout.splitlines()
for (symbol, number), shown in zip(top, readable):
    print("%6d %5.1f%%  %s" % (number, 100 * number / inside, shown[:140]))
