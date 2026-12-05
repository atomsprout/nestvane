#!/usr/bin/env python3
"""Translates the ELF files of Android trees into host code for the runtime's native execution.

Each distinct file is rewritten for one load address (experiments/g0/e3/rewrite.py) and assembled.
The runtime finds a module by the content key of the file a guest maps, not by its path, so the trees
only have to hold the same bytes as the image the guest boots: an init root collected by
tools/prepare-init-root.py, and unpacked APEX directories from the build.

usage: build-native-code.py <output directory> <tree>... [--only <substring>]... [--ios] [--used <list>]
Writes <output>/modules.c and the translations as dynamic libraries, <output>/lib/libnative-<n>.dylib:
one image cannot hold them all. <output>/libraries.txt lists the libraries for the linker. For iOS
they are frameworks, <output>/ios/lib/NestvaneCode<n>.framework.
Translations are kept between runs while the file, its address and the rewriter stay the same.
--ios builds for iOS devices instead of this Mac, into <output>/ios.
--addresses-only only gives the files their addresses (<output>/addresses.txt) and translates nothing.
--used <list> leaves translations out of the libraries: <list> has the lines "native module used: <key>
<base> <name>" that the runtime prints with NESTVANE_NATIVE_USED=1 for the translations a session mapped.
Left out are the spare copies that are not in the list, and what is not in the list and belongs to a
module in UNUSED_MODULES. A file without a translation still runs: it is interpreted in place.
"""
import concurrent.futures
import os
import plistlib
import shutil
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REWRITER = os.path.join(HERE, "../experiments/g0/e3/rewrite.py")
OPTIONS = ["--table", "--chunk-shift", "20", "--reuse", "--split-index", "--final-table"]
# Below the kernel layer's mapping arena (4 GiB and up) and above the boot image and the first stack.
FIRST_BASE, LIMIT = 0x8000_0000, 0xFFF0_0000  # the runtime has its signal return page at 0xFFFF_0000
ART_SENTINEL = (0xEBAC_0000, 0xEBB0_0000)
KEY_BYTES = 16384
IOS = "--ios" in sys.argv
TARGET = (["-target", "arm64-apple-ios17.0", "-isysroot", subprocess.run(["xcrun", "--sdk", "iphoneos", "--show-sdk-path"],
           capture_output=True, text=True).stdout.strip()] if IOS else ["-arch", "arm64"])
LIBRARIES = 12  # a fixed number, so that the app project can name them
# Modules for hardware and services that the guest does not have. Their files stay in the image, which
# the boot class path and the system server are built against.
UNUSED_MODULES = ("com.android.bt", "com.android.wifi", "com.android.uwb", "com.android.nfcservices",
                  "com.android.adservices", "com.android.ondevicepersonalization", "com.android.healthfitness",
                  "com.android.devicelock", "com.android.rkpd", "com.android.virt", "com.android.npumanager",
                  "com.android.neuralnetworks", "com.android.hardware.neuralnetworks", "com.android.webapp",
                  "com.android.uprobestats", "com.android.profiling")
# Rewritten code reaches the runtime's entries through the context: a call across images would go
# through a linker stub, which uses registers that belong to the guest. x27 is the runtime's and is
# loaded again when the guest is entered. The offsets are NativeContext::svcEntry and trapEntry.
SVC = """.text
.p2align 2
.private_extern _guest_svc
_guest_svc:
\tldr x27, [x25, #864]
\tbr x27
.private_extern _guest_trap
_guest_trap:
\tldr x27, [x25, #872]
\tbr x27
"""


def content_key(path):
    """FNV-1a over the start of the file, mixed with its size. NativeCode.cpp computes the same."""
    with open(path, "rb") as file:
        data = file.read(KEY_BYTES)
    value = 0xCBF29CE484222325
    for byte in data:
        value = ((value ^ byte) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return ((value ^ os.path.getsize(path)) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF


def load_size(path):
    """The span of an ELF's loadable segments, or None unless it is arm64 code."""
    with open(path, "rb") as file:
        data = file.read(64)
        if len(data) < 64 or data[:4] != b"\x7fELF" or data[4] != 2 or struct.unpack_from("<H", data, 18)[0] != 183:
            return None
        phoff, = struct.unpack_from("<Q", data, 32)
        size, count = struct.unpack_from("<HH", data, 54)
        file.seek(phoff)
        headers = file.read(size * count)
    loads = [(struct.unpack_from("<I", headers, index * size + 4)[0], struct.unpack_from("<Q", headers, index * size + 16)[0],
              struct.unpack_from("<Q", headers, index * size + 40)[0])
             for index in range(count) if struct.unpack_from("<I", headers, index * size)[0] == 1]
    if not loads or not any(flags & 1 for flags, _, _ in loads):
        return None
    return max(address + length for _, address, length in loads)


def translate(job):
    symbol, path, base, objects, stamp = job
    assembly, output, record = (os.path.join(objects, symbol + suffix) for suffix in (".S", ".o", ".stamp"))
    if os.path.exists(output) and os.path.exists(record) and open(record).read() == stamp:
        return symbol, "kept"
    # The entry stubs of --reuse follow all of a module's code, and from the code of a library as large
    # as WebView's (`--extra`, named ..._x) a branch back from them does not reach.
    options = [option for option in OPTIONS if option != "--reuse"] if symbol.endswith("_x") else OPTIONS
    result = subprocess.run([sys.executable, REWRITER, *options, "--base", hex(base), "--name", symbol, path, assembly],
                            capture_output=True, text=True)
    if result.returncode:
        return symbol, "FAILED " + result.stderr.strip().splitlines()[-1]
    subprocess.run(["clang", *TARGET, "-x", "assembler", "-c", assembly, "-o", output], check=True)
    os.remove(assembly)  # the largest are gigabytes
    open(record, "w").write(stamp)
    return symbol, result.stdout.splitlines()[0]


def stored_libraries(apk, directory):
    """The ELF files stored uncompressed in an APK, each written to `directory` as the runtime sees
    it: from its place in the APK to the end of its section headers (native::mappedCode)."""
    import zipfile
    try:
        archive = zipfile.ZipFile(apk)
    except (zipfile.BadZipFile, OSError):
        return []
    found = []
    with open(apk, "rb") as file:
        for entry in archive.infolist():
            if entry.compress_type != zipfile.ZIP_STORED or not entry.filename.endswith(".so"):
                continue
            file.seek(entry.header_offset)
            header = file.read(30)
            name_length, extra_length = struct.unpack_from("<HH", header, 26)
            file.seek(entry.header_offset + 30 + name_length + extra_length)
            data = file.read(entry.file_size)
            if len(data) < 64 or data[:4] != b"\x7fELF":
                continue
            sections, = struct.unpack_from("<Q", data, 40)
            entry_size, count = struct.unpack_from("<HH", data, 58)
            length = sections + entry_size * count
            if length > len(data):
                continue
            os.makedirs(directory, exist_ok=True)
            digest = 0xCBF29CE484222325
            for byte in data[:KEY_BYTES]:
                digest = ((digest ^ byte) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
            library = os.path.join(directory, "%016x-%d-%s" % (digest, length, os.path.basename(entry.filename)))
            if not os.path.exists(library) or os.path.getsize(library) != length:
                with open(library, "wb") as output:
                    output.write(data[:length])
            found.append((entry.filename, library))
    return found


def main():
    arguments = [argument for index, argument in enumerate(sys.argv[1:], 1)
                 if not argument.startswith("--") and sys.argv[index - 1] not in ("--only", "--used", "--extra")]
    # --extra <ELF file>@<address>: a library that is not in the trees, translated for an address the
    # runtime gives it: WebView's (webViewBase in runtime/NativeCode.hpp), which is stored in its APK.
    extras = [sys.argv[index + 1].rsplit("@", 1) for index, argument in enumerate(sys.argv) if argument == "--extra"]
    used = None
    if "--used" in sys.argv:
        used = set()
        for line in open(sys.argv[sys.argv.index("--used") + 1]):
            fields = line.split()
            if fields[:3] == ["native", "module", "used:"]:
                used.add((int(fields[3], 16), int(fields[4], 16)))
    modules_file = os.path.join(os.path.abspath(arguments[0]), "modules.c")
    only = [sys.argv[index + 1] for index, argument in enumerate(sys.argv) if argument == "--only"]
    out, trees = os.path.abspath(arguments[0]), [os.path.abspath(tree) for tree in arguments[1:]]
    if IOS:
        out = os.path.join(out, "ios")
    objects, libraries = os.path.join(out, "obj"), os.path.join(out, "lib")
    os.makedirs(objects, exist_ok=True)
    os.makedirs(libraries, exist_ok=True)
    version = str(os.path.getmtime(REWRITER)) + " ".join(OPTIONS)

    # Files with the same bytes under several paths each get a translation, at an address of their own:
    # one process may load several of them, such as the system's and the vendor's copy of a library.
    files, copies = {}, {}
    extra_keys = {content_key(path) for path, _ in extras}
    stored = os.path.join(out, "apk-libraries")
    for tree in trees:
        for directory, _, names in os.walk(tree):
            for name in names:
                path = os.path.join(directory, name)
                if os.path.islink(path) or (only and not any(part in path for part in only)):
                    continue
                # A library stored uncompressed in an APK is loaded straight out of it. It is written
                # out as a file of its own to be translated; the runtime finds the same bytes in the
                # APK and tells the linker the address by the APK and the offset (2.5).
                candidates = [(path, path[len(tree):])]
                if name.endswith(".apk"):
                    candidates = [(library, path[len(tree):] + "!/" + entry)
                                  for entry, library in stored_libraries(path, stored)]
                for path, guest in candidates:
                    size = load_size(path)
                    if size is None:
                        continue
                    key = content_key(path)
                    if key in extra_keys and guest != path[len(tree):]:
                        continue  # WebView's library, which --extra translates for its own address
                    copy = copies[key] = copies.get(key, -1) + 1
                    files[(key, copy)] = (path, size, guest)
    # One process can load a file twice. An app's class loader namespace loads its own instance of
    # every platform library that is not public, and the system server loads the compiled code of its
    # class path again after the zygote has. Those files, and libraries whose bytes exist under several
    # paths, get one translation to spare. Spares sort last, so that adding one moves nothing else.
    for key, last in list(copies.items()):
        path, size, guest = files[(key, 0)]
        twice = any(files[(key, copy)][2].startswith(("/system/lib64/", "/system_ext/lib64/", "/product/lib64/")) or
                    ("/framework/oat/" in files[(key, copy)][2] and ".apk@classes" not in files[(key, copy)][2])
                    for copy in range(last + 1))
        if last > 0 or twice:
            files[(key, last + 1)] = (path, size, "~spare of " + guest)
    # A translation is for one address, and translating everything takes a quarter of an hour. The
    # addresses given out are kept in a file, so that taking files out of the trees or adding some
    # leaves the others where they are: a new file gets an address after all of them.
    address_file = os.path.join(os.path.abspath(arguments[0]), "addresses.txt")
    addresses = {}
    if os.path.exists(address_file):
        for line in open(address_file):
            key, copy, start, end = line.split()
            addresses[(int(key, 16), int(copy))] = (int(start, 16), int(end, 16))
    # A file that is no longer in the trees (an earlier build of a jar's compiled code) gives its
    # addresses back: a rebuilt image changes dozens of large files, and the range would run out.
    addresses = {entry: span for entry, span in addresses.items() if entry in files}
    # ART keeps a page that must fault at 0xebad4000 (the sentinel for its bad register values,
    # Context::kBadGprBase): a module laid over it could not be mapped in any process.
    addresses = {entry: span for entry, span in addresses.items() if span[1] <= ART_SENTINEL[0] or span[0] >= ART_SENTINEL[1]}
    taken = sorted([*addresses.values(), ART_SENTINEL])
    jobs, base = [], max([FIRST_BASE] + [end for _, end in taken])

    def place(size):
        """The lowest free span of 256 KiB units that holds `size` bytes and a guard."""
        nonlocal base
        need = (size + 0x10000 + 0x3FFFF) & ~0x3FFFF
        start = FIRST_BASE
        for index, (low, high) in enumerate(taken):
            if low - start >= need:
                break
            start = max(start, high)
        taken.append((start, start + need))
        taken.sort()
        base = max(base, start + need)
        return start, start + need
    for (key, copy), (path, size, guest) in sorted(files.items(), key=lambda item: item[1][2]):
        image = path[:-4] + ".art"
        if path.endswith(".oat") and os.path.exists(image):
            # Compiled boot class path code. ART maps it where its image expects it, which the image
            # header records as oat_file_begin.
            with open(image, "rb") as file:
                start, = struct.unpack_from("<I", file.read(36), 32)
        elif (key, copy) in addresses:
            start = addresses[(key, copy)][0]
        else:
            # Bionic's CFI shadow has one entry per 256 KiB, which tells whose code is there: two
            # libraries must not share one (the linker's kLibraryAlignment).
            start, end = place(size)
            addresses[(key, copy)] = (start, end)
        symbol = "m%016x_%d" % (key, copy)
        jobs.append((symbol, path, start, objects, "%s %x %x" % (version, key, start), guest, key, os.path.getsize(path)))
    for path, address in extras:
        key = content_key(path)
        symbol = "m%016x_x" % key
        jobs.append((symbol, os.path.abspath(path), int(address, 16), objects,
                     "%s %x %s" % (version, key, address), "/extra/" + os.path.basename(path), key, os.path.getsize(path)))
    if base > LIMIT:
        sys.exit("the modules need 0x%x bytes of guest addresses and 0x%x are set aside" % (base - FIRST_BASE, LIMIT - FIRST_BASE))
    with open(address_file, "w") as file:
        for (key, copy), (start, end) in sorted(addresses.items(), key=lambda item: item[1]):
            file.write("%016x %d %x %x\n" % (key, copy, start, end))
    print("modules=%d prelinked 0x%x-0x%x" % (len(jobs), FIRST_BASE, base), flush=True)
    if "--addresses-only" in sys.argv:
        return
    if used is not None:
        # Every file keeps its address, so a translation that is left out now needs no other to change.
        def wanted(job):
            if (job[6], job[2]) in used:
                return True
            # The system server loads every module's service jar, whether its hardware exists or not.
            if "@javalib@service-" in job[5]:
                return True
            # Compiled Java code stays, whatever module it is of: on an iPhone 17 Pro the device lock
            # controller started at every start of Android and, with its .odex interpreted in place,
            # stopped with SIGSEGV (2026-12-05, the first build of 2.4).
            if job[5].endswith((".odex", ".oat")) and not job[5].startswith("~spare"):
                return True
            return not job[5].startswith("~spare") and not any(
                "/%s/" % module in job[5] or "apex@%s@" % module in job[5] or "/%s." % module in job[5] for module in UNUSED_MODULES)
        left_out = [job for job in jobs if not wanted(job)]
        jobs = [job for job in jobs if wanted(job)]
        print("left out=%d of %d" % (len(left_out), len(left_out) + len(jobs)), flush=True)
        def megabytes(some):
            return sum(os.path.getsize(os.path.join(objects, job[0] + ".o")) for job in some
                       if os.path.exists(os.path.join(objects, job[0] + ".o"))) >> 20
        spares = [job for job in left_out if job[5].startswith("~spare")]
        print("  spare copies: %d, %d MiB; modules of absent hardware: %d, %d MiB" % (
            len(spares), megabytes(spares), len(left_out) - len(spares),
            megabytes([job for job in left_out if not job[5].startswith("~spare")])), flush=True)

    failed = set()
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(4, (os.cpu_count() or 8) - 2)) as pool:
        for (symbol, summary), job in zip(pool.map(translate, [job[:5] for job in jobs]), jobs):
            if summary.startswith("FAILED"):
                failed.add(symbol)
            if summary != "kept":
                print("%-70s base=0x%x %s" % (job[5][-70:], job[2], " ".join(summary.split()[:3])), flush=True)
    jobs = [job for job in jobs if job[0] not in failed]
    lines = ["#include <stdint.h>",
             "struct NativeModule { uint64_t key, size; const uint64_t* info; uint64_t base; const char* name; };"]
    lines += ["extern const uint64_t guest_module_%s[];" % job[0] for job in jobs]
    lines.append("const struct NativeModule nestvane_native_modules[] = {")
    lines += ['    {0x%xull, %d, guest_module_%s, 0x%xull, "%s"},' % (job[6], job[7], job[0], job[2], job[5]) for job in jobs]
    lines += ["};", "const int nestvane_native_module_count = %d;" % len(jobs)]
    open(modules_file, "w").write("\n".join(lines) + "\n")

    sizes = [os.path.getsize(os.path.join(objects, job[0] + ".o")) for job in jobs]
    groups, size, share = [[] for _ in range(LIBRARIES)], 0, sum(sizes) / LIBRARIES
    for job, length in zip(jobs, sizes):
        groups[min(LIBRARIES - 1, int(size / share))].append(job[0])
        size += length
    svc = os.path.join(objects, "svc.o")
    subprocess.run(["clang", *TARGET, "-x", "assembler", "-c", "-", "-o", svc], input=SVC, text=True, check=True)

    # An iOS app may not carry bare dynamic libraries: there each one is a framework.
    def product(index):
        if not IOS:
            return os.path.join(libraries, "libnative-%d.dylib" % index), "@rpath/libnative-%d.dylib" % index
        name = "NestvaneCode%d" % index
        return os.path.join(libraries, name + ".framework", name), "@rpath/%s.framework/%s" % (name, name)

    def link(item):
        index, symbols = item
        (library, install_name), listing = product(index), os.path.join(out, "objects-%d.txt" % index)
        content = "".join(os.path.join(objects, symbol + ".o") + "\n" for symbol in symbols)
        # Linked again when the system it is built for changes, too.
        built_for = listing + ".target"
        if os.path.exists(library) and os.path.exists(listing) and open(listing).read() == content and \
                os.path.exists(built_for) and open(built_for).read() == " ".join(TARGET[:2]) and \
                all(os.path.getmtime(os.path.join(objects, symbol + ".o")) < os.path.getmtime(library) for symbol in symbols):
            return
        open(listing, "w").write(content)
        open(built_for, "w").write(" ".join(TARGET[:2]))
        os.makedirs(os.path.dirname(library), exist_ok=True)
        if IOS:
            name = os.path.basename(library)
            with open(os.path.join(os.path.dirname(library), "Info.plist"), "wb") as file:
                plistlib.dump({"CFBundleIdentifier": "com.atomsprout.nestvane.code%d" % index, "CFBundleName": name,
                               "CFBundleExecutable": name, "CFBundlePackageType": "FMWK", "CFBundleVersion": "1",
                               "CFBundleShortVersionString": "0.1", "CFBundleSupportedPlatforms": ["iPhoneOS"],
                               "MinimumOSVersion": "17.0"}, file)
        result = subprocess.run(["clang", *TARGET, "-dynamiclib", "-o", library, "-install_name", install_name,
                                 "-Wl,-filelist," + listing, svc], capture_output=True, text=True)
        if result.returncode:
            sys.exit("linking %s failed: %s" % (library, result.stderr[-2000:]))
    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
        list(pool.map(link, enumerate(groups)))
    wanted_names = {os.path.basename(os.path.dirname(product(index)[0]) if IOS else product(index)[0]) for index in range(len(groups))}
    for name in os.listdir(libraries):
        if name not in wanted_names:
            path = os.path.join(libraries, name)
            shutil.rmtree(path) if os.path.isdir(path) else os.remove(path)
    open(os.path.join(out, "libraries.txt"), "w").write("".join("-lnative-%d\n" % index for index in range(len(groups))))
    print("translated=%d failed=%d libraries=%d" % (len(jobs), len(failed), len(groups)))


if __name__ == "__main__":
    main()
