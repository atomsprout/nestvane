#!/usr/bin/env python3
"""Translates ELF files that are not part of Android's image, such as an app's own libraries, into one
signed dynamic library that Nestvane loads from its data container at start (runtime/NativeCode.cpp,
loadExtraLibraries), so that this code runs natively instead of in the interpreter.

usage: translate-extra.py <output directory> <name> <ELF file>... --identity <signing identity>
                          [--first-base <hex address>] [--device <udid>]

The files must have exactly the bytes the guest will load: a translation is found by the content of
the file. Each gets a load address of its own from --first-base on (0xf0000000 by default: above the
prelinked modules of the image, below the runtime's signal return page). Writes <output>/<name>.dylib,
signed with the identity (a SHA-1 hash or name of the Apple Development identity of the team that
signed Nestvane: iOS refuses code signed otherwise). With --device it is copied into Nestvane's
Library/Translations on that device; it is used from the next start of the app.
"""
import concurrent.futures
import importlib.util
import os
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("build_native_code", os.path.join(HERE, "build-native-code.py"))
build = importlib.util.module_from_spec(spec)
spec.loader.exec_module(build)

LIMIT = 0xFFF0_0000  # the signal return page is at 0xffff0000
SDK = subprocess.run(["xcrun", "--sdk", "iphoneos", "--show-sdk-path"], capture_output=True, text=True).stdout.strip()
TARGET = ["-target", "arm64-apple-ios17.0", "-isysroot", SDK]


def option(name, default=None):
    return sys.argv[sys.argv.index(name) + 1] if name in sys.argv else default


def program_headers(path):
    data = open(path, "rb").read(1 << 16)
    offset, = struct.unpack_from("<Q", data, 32)
    size, count = struct.unpack_from("<HH", data, 54)
    # type, flags, offset, address, physical, file size, memory size, alignment
    return [struct.unpack_from("<IIQQQQQQ", data, offset + index * size) for index in range(count)]


def needs_compat(path):
    return any(header[0] == 1 and 1 < header[7] < 0x4000 for header in program_headers(path))


def compat_shift(path):
    """How far above the page it reserved the linker puts a file it loads for 16 KiB app compatibility
    (bionic's linker_phdr_16kib_compat.cpp): far enough for the end of the RELRO segment, or the start
    of the first writable segment where there is none, to land on a 16 KiB boundary."""
    headers = program_headers(path)
    writable = [header for header in headers if header[0] == 1 and header[1] & 6 == 6]
    relro = [header for header in headers if header[0] == 0x6474e552]
    if not writable or len(relro) > 1 or (relro and relro[0][3] != writable[0][3]):
        return 0
    boundary = (relro[0][3] + relro[0][6] + 0xfff) & ~0xfff if relro else writable[0][3] & ~0xfff
    return -boundary % 0x4000


def main():
    values = {option(name) for name in ("--identity", "--first-base", "--device")}
    arguments = [argument for index, argument in enumerate(sys.argv[1:], 1)
                 if not argument.startswith("--") and not (sys.argv[index - 1].startswith("--") and argument in values)]
    if len(arguments) < 3 or not option("--identity"):
        sys.exit(__doc__)
    out, name, files = os.path.abspath(arguments[0]), arguments[1], [os.path.abspath(path) for path in arguments[2:]]
    objects = os.path.join(out, "obj-" + name)
    os.makedirs(objects, exist_ok=True)
    base = int(option("--first-base", "0xf0000000"), 16)
    jobs, modules = [], []
    # An app with a library laid out for 4 KiB pages has all its libraries loaded for 16 KiB app
    # compatibility: read into memory a little above the address the linker reserved (compat_shift).
    # The translation is made for where the code then is; the kernel layer gives the linker the page.
    compat = "--no-compat" not in sys.argv and any(needs_compat(path) for path in files)
    for path in files:
        size = build.load_size(path)
        if size is None:
            sys.exit("%s is not an arm64 ELF file with code" % path)
        key = build.content_key(path)
        start = base + (compat_shift(path) if compat else 0)
        symbol = "e%016x_%x" % (key, start)
        jobs.append((symbol, path, start))
        modules.append((key, os.path.getsize(path), symbol, start, os.path.basename(path)))
        # Like the prelinked modules: 256 KiB units (bionic's CFI shadow) and a guard after each.
        base += (size + 0x10000 + 0x3FFFF) & ~0x3FFFF
    if base > LIMIT:
        sys.exit("the files need guest addresses up to 0x%x, beyond 0x%x" % (base, LIMIT))
    def translate(job):
        symbol, path, start = job
        assembly, output = os.path.join(objects, symbol + ".S"), os.path.join(objects, symbol + ".o")
        stamp = os.path.join(objects, symbol + ".stamp")
        if os.path.exists(output) and os.path.exists(stamp):
            return job, "kept"
        # Inline stubs: an app's compiled Java code translates to more than a b reaches (128 MiB).
        result = subprocess.run([sys.executable, build.REWRITER, *build.OPTIONS, "--inline-stubs", "--base", hex(start), "--name", symbol, path, assembly],
                                capture_output=True, text=True)
        if result.returncode:
            return job, "FAILED " + (result.stderr.strip().splitlines() or ["?"])[-1]
        subprocess.run(["clang", *TARGET, "-x", "assembler", "-c", assembly, "-o", output], check=True)
        os.remove(assembly)
        open(stamp, "w").write("done")
        return job, " ".join(result.stdout.splitlines()[0].split()[:3])
    # A file that cannot be translated keeps its address and is interpreted, as before.
    failed = set()
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(4, (os.cpu_count() or 8) - 2)) as pool:
        for (symbol, path, start), summary in pool.map(translate, jobs):
            if summary.startswith("FAILED"):
                failed.add(symbol)
            print("%-40s base=0x%x %s" % (os.path.basename(path)[-40:], start, summary), flush=True)
    jobs = [job for job in jobs if job[0] not in failed]
    modules = [module for module in modules if module[2] not in failed]
    lines = ["#include <stdint.h>",
             "struct NativeModule { uint64_t key, size; const uint64_t* info; uint64_t base; const char* name; };"]
    lines += ["extern const uint64_t guest_module_%s[];" % symbol for _, _, symbol, _, _ in modules]
    lines.append("__attribute__((visibility(\"default\"))) const struct NativeModule nestvane_extra_modules[] = {")
    lines += ['    {0x%xull, %d, guest_module_%s, 0x%xull, "%s"},' % (key, size, symbol, start, label)
              for key, size, symbol, start, label in modules]
    lines += ["};", "__attribute__((visibility(\"default\"))) const int nestvane_extra_module_count = %d;" % len(modules)]
    listing = os.path.join(objects, "modules.c")
    open(listing, "w").write("\n".join(lines) + "\n")
    svc = os.path.join(objects, "svc.o")
    subprocess.run(["clang", *TARGET, "-x", "assembler", "-c", "-", "-o", svc], input=build.SVC, text=True, check=True)
    library = os.path.join(out, name + ".dylib")
    subprocess.run(["clang", *TARGET, "-dynamiclib", "-o", library, "-install_name", "@rpath/%s.dylib" % name, listing, svc,
                    *[os.path.join(objects, symbol + ".o") for symbol, _, _ in jobs]], check=True)
    subprocess.run(["codesign", "-f", "-s", option("--identity"), library], check=True, capture_output=True)
    print("%s: %d modules, %.1f MiB" % (library, len(modules), os.path.getsize(library) / (1 << 20)))
    if option("--device"):
        subprocess.run(["xcrun", "devicectl", "device", "copy", "to", "--device", option("--device"), "--domain-type", "appDataContainer",
                        "--domain-identifier", "com.atomsprout.nestvane", "--source", library,
                        "--destination", "Library/Translations/%s.dylib" % name], check=True, capture_output=True)
        print("copied into Nestvane's Library/Translations")


if __name__ == "__main__":
    main()
