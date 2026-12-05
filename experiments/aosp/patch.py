#!/usr/bin/env python3
"""Patches an AOSP android-17.0.0_r1 checkout so that guest code never uses x25-x28.

The Nestvane rewriter (experiments/g0/e3/rewrite.py) keeps the host runtime's state in those
registers, so every guest binary has to leave them alone. x18 is also kept out of generated code
because iOS zeroes it on every kernel entry.

usage: patch.py <aosp root>      (safe to run again; every edit checks whether it is already applied)
"""
import os
import sys

ROOT = sys.argv[1]
RESERVED = ("x25", "x26", "x27", "x28")


def edit(path, replacements, marker):
    """Applies (old, new) pairs once. `marker` is text that only exists after patching."""
    full = os.path.join(ROOT, path)
    text = open(full).read()
    if marker in text:
        print("already patched", path)
        return
    for old, new in replacements:
        if text.count(old) != 1:
            sys.exit("%s: expected exactly one match for %r, found %d" % (path, old[:60], text.count(old)))
        text = text.replace(old, new)
    if marker not in text:
        sys.exit("%s: marker missing after patch" % path)
    open(full, "w").write(text)
    print("patched", path)


# C, C++ and assembly for every arm64 device module.
edit("build/soong/cc/config/arm64_device.go", [(
    '''		"-fstack-clash-protection",
	}
''', '''		"-fstack-clash-protection",

		// Nestvane: registers owned by the host runtime.
		"-ffixed-x18",
		"-ffixed-x25",
		"-ffixed-x26",
		"-ffixed-x27",
		"-ffixed-x28",
	}
''')], "Nestvane: registers owned by the host runtime")

# Rust for every arm64 device module. These are LLVM subtarget features.
edit("build/soong/rust/config/arm64_device.go", [(
    '''		"-C force-frame-pointers=y",
''', '''		"-C force-frame-pointers=y",
		// Nestvane: registers owned by the host runtime.
		"-C target-feature=+reserve-x18,+reserve-x25,+reserve-x26,+reserve-x27,+reserve-x28",
''')], "Nestvane: registers owned by the host runtime")

# setjmp must neither scramble the reserved registers in place nor restore them: the rewritten
# code uses them between any two guest instructions, and after a fork a saved value is the parent's.
edit("bionic/libc/arch-arm64/bionic/setjmp.S", [
    ("  eor x25, x25, \\reg\n  eor x26, x26, \\reg\n  eor x27, x27, \\reg\n  eor x28, x28, \\reg\n",
     "  // Nestvane: x25-x28 belong to the host runtime and are neither mangled, saved nor restored.\n"),
    ("  stp x28, x29, [x0, #(_JB_X28_X29 * 8)]\n  stp x26, x27, [x0, #(_JB_X26_X27 * 8)]\n  stp x24, x25, [x0, #(_JB_X24_X25 * 8)]\n",
     "  stp xzr, x29, [x0, #(_JB_X28_X29 * 8)]\n  stp xzr, xzr, [x0, #(_JB_X26_X27 * 8)]\n  stp x24, xzr, [x0, #(_JB_X24_X25 * 8)]\n"),
    ("  ldp x28, x29, [x0, #(_JB_X28_X29 * 8)]\n  ldp x26, x27, [x0, #(_JB_X26_X27 * 8)]\n  ldp x24, x25, [x0, #(_JB_X24_X25 * 8)]\n",
     "  ldr x29, [x0, #(_JB_X28_X29 * 8 + 8)]\n  ldr x24, [x0, #(_JB_X24_X25 * 8)]\n"),
], "Nestvane: x25-x28 belong to the host runtime")

# ---------------------------------------------------------------- ART
# Compiled code must not allocate the reserved registers.
edit("art/compiler/optimizing/code_generator_arm64.h", [(
    "Location ARM64ReturnLocation(DataType::Type return_type);\n",
    "// Nestvane: registers owned by the host runtime. Compiled code never touches them.\n"
    "const vixl::aarch64::CPURegList nestvane_reserved_core_registers(\n"
    "    vixl::aarch64::x25, vixl::aarch64::x26, vixl::aarch64::x27, vixl::aarch64::x28);\n"
    "Location ARM64ReturnLocation(DataType::Type return_type);\n")], "nestvane_reserved_core_registers")
edit("art/compiler/optimizing/code_generator_arm64.cc", [(
    "  reserved_core_registers.Combine(runtime_reserved_core_registers);\n",
    "  reserved_core_registers.Combine(runtime_reserved_core_registers);\n"
    "  reserved_core_registers.Combine(nestvane_reserved_core_registers);\n")], "nestvane_reserved_core_registers")
edit("art/compiler/optimizing/fast_compiler_arm64.cc", [(
    "  vixl::aarch64::x24,\n  vixl::aarch64::x25,\n  vixl::aarch64::x26,\n  vixl::aarch64::x27,\n  vixl::aarch64::x28,\n",
    "  vixl::aarch64::x24,\n  // Nestvane: x25-x28 belong to the host runtime.\n")], "Nestvane: x25-x28 belong to the host runtime")


def edit_all(path, old, new, count, marker):
    full = os.path.join(ROOT, path)
    text = open(full).read()
    if marker in text:
        print("already patched", path)
        return
    if text.count(old) != count:
        sys.exit("%s: expected %d matches for %r, found %d" % (path, count, old[:60], text.count(old)))
    open(full, "w").write(text.replace(old, new))
    print("patched", path)


# JNI stubs save and restore these lists around native calls, and a native call can be fork.
edit_all("art/compiler/jni/quick/arm64/calling_convention_arm64.cc",
         "    Arm64ManagedRegister::FromXRegister(X24),\n    Arm64ManagedRegister::FromXRegister(X25),\n"
         "    Arm64ManagedRegister::FromXRegister(X26),\n    Arm64ManagedRegister::FromXRegister(X27),\n"
         "    Arm64ManagedRegister::FromXRegister(X28),\n",
         "    Arm64ManagedRegister::FromXRegister(X24),\n    // Nestvane: x25-x28 belong to the host runtime.\n",
         2, "Nestvane: x25-x28 belong to the host runtime")

# Runtime entrypoints keep their frame layouts and still store the registers, but never load them
# back: a frame written before a fork holds the parent's values.
NOTE = "    // Nestvane: x25-x28 belong to the host runtime and are not restored.\n"
edit("art/runtime/arch/arm64/asm_support_arm64.S", [
    ("    RESTORE_TWO_REGS x25, x26, 48\n    RESTORE_TWO_REGS x27, x28, 64\n", NOTE),
    ("    RESTORE_TWO_REGS_BASE \\base, x25, x26, 176\n    RESTORE_TWO_REGS_BASE \\base, x27, x28, 192\n", NOTE),
], "Nestvane: x25-x28 belong to the host runtime")
edit("art/runtime/arch/arm64/jni_entrypoints_arm64.S", [
    ("    RESTORE_TWO_REGS_BASE x29, x25, x26, 176\n    RESTORE_TWO_REGS_BASE x29, x27, x28, 192\n", NOTE),
    # x24 is saved in the same frame and restored afterwards, like x28 was.
    ("    mov   x28, x0\n", "    mov   x24, x0\n"),
    ("    mov   x0, x28\n", "    mov   x0, x24\n"),
], "Nestvane: x25-x28 belong to the host runtime")
edit("art/runtime/arch/arm64/quick_entrypoints_arm64.S", [
    ("    RESTORE_TWO_REGS x25, x26, 464\n    RESTORE_TWO_REGS x27, x28, 480\n", NOTE),
    ("    RESTORE_TWO_REGS x25, x26, 64\n    RESTORE_TWO_REGS x27, x28, 80\n", NOTE),
    ("    RESTORE_TWO_REGS x25, x26, 176\n    RESTORE_TWO_REGS x27, x28, 192\n", NOTE),
    ("    ldp x24, x25, [sp, #192]\n    ldp x26, x27, [sp, #208]\n    ldp x28, x29, [sp, #224]\n",
     "    ldr x24, [sp, #192]\n    // Nestvane: x25-x28 belong to the host runtime and are not restored.\n    ldr x29, [sp, #232]\n"),
    # The generic JNI trampoline kept the managed sp in x28. x24 is free there and restored at the end.
    ("    mov x28, sp\n    .cfi_def_cfa_register x28\n", "    mov x24, sp\n    .cfi_def_cfa_register x24\n"),
    ("    mov x1, x28     // SP for the managed frame.\n", "    mov x1, x24     // SP for the managed frame.\n"),
    ("    // Tear down the alloca.\n    mov sp, x28\n", "    // Tear down the alloca.\n    mov sp, x24\n"),
    ("    CFI_RESTORE_STATE_AND_DEF_CFA x28, FRAME_SIZE_SAVE_REFS_AND_ARGS\n", "    CFI_RESTORE_STATE_AND_DEF_CFA x24, FRAME_SIZE_SAVE_REFS_AND_ARGS\n"),
], "Nestvane: x25-x28 belong to the host runtime")

# nterp, ART's fast interpreter, is hand-written around x25-x28. It was switched off until 2.4, and
# apps' Java code ran in the switch interpreter (on an iPhone 14, about a quarter of the processor
# time of opening an app). Ported here:
#   x25 xREFS     moves to x24. x24 held the start of the handlers for the computed goto; the start
#                 is now made at every dispatch (adrp, then the opcode is inserted), in one piece
#                 of code that every handler ends by branching to: most handlers fill their 64
#                 bytes, and a third instruction of dispatch does not fit in them. The first set of
#                 handlers is aligned to 16 KiB at link time, which holds at run time because the
#                 image has 16 KiB pages; the three other sets are no longer entered.
#   x26 xCACHE    is the thread plus a constant, and is made where it is used.
#   x27 xDEXFILE  is read from the method on the frame where a shorty is looked up.
#   x28 xCSTMP    kept the return type's character over a call: x23 (xINST) does, and the next
#                 instruction is fetched after the call rather than before. For String.<init> it
#                 kept the number of the register holding `this`: read from the instruction again.
# The frame keeps its layout and still stores x25-x28, and never loads them back.
MAIN = "art/runtime/interpreter/mterp/arm64ng/main.S"
edit(MAIN, [
    ("#define xIBASE   x24\n#define xREFS    x25\n#define CFI_REFS 25\n#define xCACHE   x26\n#define xDEXFILE x27\n"
     "#define wDEXFILE w27  // Used for loading heap references to retrieve the `DexFile` pointer.\n"
     "#define xCSTMP   x28\n#define wCSTMP   w28\n",
     "// Nestvane: x25-x28 belong to the host runtime. See experiments/aosp/patch.py in its repository.\n"
     "#define xREFS    x24\n#define CFI_REFS 24\n#define wRETCHAR w14  // The return type's character while arguments are set up.\n"),
    (".macro PREPARE_OPCODE_DISPATCH\n    bfi     xIBASE, xINST, #NTERP_HANDLER_SIZE_LOG2, #8\n.endm\n",
     ".macro PREPARE_OPCODE_DISPATCH\n    .balign 4  // Nestvane: nothing to prepare, GOTO_OPCODE does it all. The generator wants a line here.\n.endm\n"),
    (".macro GOTO_OPCODE\n    br      xIBASE\n.endm\n",
     ".macro GOTO_OPCODE\n    b       NterpDispatch\n.endm\n"),
    ("NterpHandleStringInit:\n",
     "NterpDispatch:\n    adrp    ip, nterp0_op_nop\n    bfi     ip, xINST, #NTERP_HANDLER_SIZE_LOG2, #8\n    br      ip\n\n"
     "NterpHandleStringInit:\n"),
    # The dex file is no longer found while the frame is set up.
    ("      ldp wDEXFILE, \\access_flags, [x0, #ART_METHOD_DECLARING_CLASS_OFFSET]\n    .else\n"
     "      ldr wDEXFILE, [x0, #ART_METHOD_DECLARING_CLASS_OFFSET]\n    .endif\n",
     "      ldr \\access_flags, [x0, #ART_METHOD_ACCESS_FLAGS_OFFSET]\n    .endif\n"),
    ("    ldr wDEXFILE, [xDEXFILE, #MIRROR_CLASS_DEX_CACHE_OFFSET]\n    UNPOISON_HEAP_REF wDEXFILE\n", ""),
    ("    ldr xDEXFILE, [xDEXFILE, #MIRROR_DEX_CACHE_DEX_FILE_OFFSET]\n", ""),
    ("    RESTORE_TWO_REGS x23, x24, 96\n    RESTORE_TWO_REGS x25, x26, 112\n    RESTORE_TWO_REGS x27, x28, 128\n",
     "    RESTORE_TWO_REGS x23, x24, 96\n"),
    # The shorty lookup finds the dex file itself, in the register the shorty is returned in.
    (".macro GET_SHORTY_AND_LENGTH shorty, length, index, slow_path, is_proto_index=0\n",
     ".macro GET_SHORTY_AND_LENGTH shorty, length, index, slow_path, is_proto_index=0\n"
     "   // The `DexFile` of the method on the frame, as `ArtMethod::GetDexFile()` without read barrier.\n"
     "   ldr ip2, [sp]\n"
     "   ldr wip2, [ip2, #ART_METHOD_DECLARING_CLASS_OFFSET]\n"
     "   ldr wip2, [ip2, #MIRROR_CLASS_DEX_CACHE_OFFSET]\n"
     "   UNPOISON_HEAP_REF wip2\n"
     "   ldr \\shorty, [ip2, #MIRROR_DEX_CACHE_DEX_FILE_OFFSET]\n"),
    ("     ldr ip2, [xDEXFILE, #DEX_FILE_PROTO_IDS_OFFSET]\n", "     ldr ip2, [\\shorty, #DEX_FILE_PROTO_IDS_OFFSET]\n"),
    ("     ldp ip, ip2, [xDEXFILE, #DEX_FILE_METHOD_IDS_OFFSET]\n", "     ldp ip, ip2, [\\shorty, #DEX_FILE_METHOD_IDS_OFFSET]\n"),
    ("   ldr ip2, [xDEXFILE, #DEX_FILE_STRING_IDS_OFFSET]\n   ldr \\shorty, [xDEXFILE, #DEX_FILE_DATA_BEGIN_OFFSET]\n",
     "   ldr ip2, [\\shorty, #DEX_FILE_STRING_IDS_OFFSET]\n   ldr \\shorty, [\\shorty, #DEX_FILE_DATA_BEGIN_OFFSET]\n"),
    # The return type's character.
    ("     ldrb wCSTMP, [xSHORTY]  // load return arg character\n     b .Lsetup_finished_${suffix}\n",
     "     ldrb wRETCHAR, [xSHORTY]  // load return arg character\n     b .Lsetup_finished_${suffix}\n"),
    ("     ldrb wCSTMP, [xSHORTY]  // load return arg character\n     b .Lsetup_finished_range_${suffix}\n",
     "     ldrb wRETCHAR, [xSHORTY]  // load return arg character\n     b .Lsetup_finished_range_${suffix}\n"),
    # The entry used x24 for the shorty before it became the start of the handlers.
    ("    GET_SHORTY_AND_LENGTH xIBASE, w9, x10, slow_path=.Lsetup_with_shorty_slow_path\n",
     "    GET_SHORTY_AND_LENGTH x12, w9, x10, slow_path=.Lsetup_with_shorty_slow_path\n"),
    ("    GET_SHORTY_AND_LENGTH_SLOW_PATH xIBASE, w9, resume=.Lsetup_with_shorty_continue\n",
     "    GET_SHORTY_AND_LENGTH_SLOW_PATH x12, w9, resume=.Lsetup_with_shorty_continue\n"),
    ("    adr xIBASE, nterp3_op_nop\n    ubfiz ip, xIBASE, #2, #14  // (nterp3_op_nop >> 12) & 3) * 16KiB\n    sub xIBASE, xIBASE, ip\n\n"
     "    // Set xCACHE\n    add xCACHE, xSELF, #THREAD_INTERPRETER_CACHE_OFFSET\n", ""),
    ("   add      ip, xCACHE, ip2, lsl #4        // entry address within the cache\n",
     "   add      ip, xSELF, ip2, lsl #4\n   add      ip, ip, #THREAD_INTERPRETER_CACHE_OFFSET  // entry address within the cache\n"),
    # String.<init>: the register holding `this` is read from the instruction again after the call.
    ("    ubfx wCSTMP, wARGS, #0, #4        // Remember `this` vreg number in a callee-save register.\n", ""),
    ("    mov wCSTMP, wARGS                 // Remember `this` vreg number in a callee-save register.\n", ""),
    (".Ldone_return_stringInit:\n    FETCH_ADVANCE_INST 3\n    GET_VREG w1, wCSTMP               // Get `this`.\n",
     ".Ldone_return_stringInit:\n    FETCH w9, 2\n    and w9, w9, #0xf\n    FETCH_ADVANCE_INST 3\n    GET_VREG w1, w9                   // Get `this`.\n"),
    (".Ldone_return_range_stringInit:\n    FETCH_ADVANCE_INST 3\n    GET_VREG w1, wCSTMP               // Get `this`.\n",
     ".Ldone_return_range_stringInit:\n    FETCH w9, 2\n    FETCH_ADVANCE_INST 3\n    GET_VREG w1, w9                   // Get `this`.\n"),
    ("      .text\n      .balign 4096\n", "      .text\n      .balign 16384  // Nestvane: see GOTO_OPCODE.\n"),
], "Nestvane: x25-x28 belong to the host runtime")
edit_all(MAIN, "    add x9, xIBASE, #1  // shorty + 1  ; ie skip return arg character\n",
         "    add x9, x12, #1  // shorty + 1  ; ie skip return arg character (Nestvane: x12)\n", 2, "(Nestvane: x12)")
edit_all(MAIN, "ldrb wCSTMP, [xSHORTY], #1  // load return arg character, advance to args at shorty + 1\n",
         "ldrb wRETCHAR, [xSHORTY], #1  // load return arg character, advance to args at shorty + 1\n", 2, "ldrb wRETCHAR, [xSHORTY], #1")
edit_all(MAIN, "   FETCH_ADVANCE_INST ${invoke_code_units}\n%  if is_polymorphic:\n",
         "   mov wINST, wRETCHAR  // Nestvane: over the call\n%  if is_polymorphic:\n", 2, "mov wINST, wRETCHAR")
edit_all(MAIN, "   PREPARE_OPCODE_DISPATCH\n%  setup_return_value(\"wCSTMP\")\n",
         "   mov w9, wINST\n   FETCH_ADVANCE_INST ${invoke_code_units}\n   PREPARE_OPCODE_DISPATCH\n%  setup_return_value(\"w9\")\n", 2, "setup_return_value(\"w9\")")
# NESTVANE_NO_NTERP in the environment (init.environ.rc of the root) sends everything back to the
# switch interpreter, for comparing the two with one build and for when nterp is the suspect.
edit("art/runtime/interpreter/mterp/nterp.cc", [(
    "    case InstructionSet::kThumb2:\n    case InstructionSet::kArm64:\n      return kReserveMarkingRegister && !kUseTableLookupReadBarrier;\n",
    "    case InstructionSet::kThumb2:\n      return kReserveMarkingRegister && !kUseTableLookupReadBarrier;\n"
    "    case InstructionSet::kArm64: {\n"
    "      static const bool off = getenv(\"NESTVANE_NO_NTERP\") != nullptr;  // Nestvane: a switch.\n"
    "      return !off && kReserveMarkingRegister && !kUseTableLookupReadBarrier;\n"
    "    }\n")],
    "Nestvane: a switch")

# Reading the thread's cache takes one more instruction now, and two handlers had no room for it.
INVOKE = "art/runtime/interpreter/mterp/arm64ng/invoke.S"
edit_all(INVOKE, "#ifdef USE_HEAP_POISONING\n", "#if 1  // Nestvane: as with heap poisoning, to keep the handler in 64 bytes.\n", 2,
         "Nestvane: as with heap poisoning")
edit(INVOKE, [
    ("%  slow_path = '1f' if is_super and range else add_slow_path( \\\n%      invoke_direct_or_super_slow_path, range, is_super)\n",
     "%  slow_path = add_slow_path(invoke_direct_or_super_slow_path, range, is_super)  # Nestvane: never in the handler\n"),
    ("   b $helper\n%  if is_super and range:\n1:\n%    invoke_direct_or_super_slow_path(range, is_super)\n", "   b $helper\n"),
], "Nestvane: never in the handler")

# A method that got hot in a loop is still compiled, and is entered compiled the next time it is
# called; nterp does not jump into the compiled code in the middle of the loop, because the frame it
# would hand over lists x25-x28.
edit("art/runtime/interpreter/mterp/nterp.cc", [(
    "    if (dex_pc_ptr != nullptr) {\n      // This could be a loop back edge, check if we can OSR.\n",
    "    dex_pc_ptr = nullptr;  // Nestvane: no on-stack replacement from nterp.\n    if (dex_pc_ptr != nullptr) {\n      // This could be a loop back edge, check if we can OSR.\n")],
    "Nestvane: no on-stack replacement from nterp")

# ---------------------------------------------------------------- dynamic linker
# The host translates each system ELF ahead of time for one load address, and tells the linker in
# the auxiliary vector: entry 0x4e56 points at records of (device, inode, address) and entry 0x4e57
# is their count. On a real kernel the entries are absent and nothing changes. It is not a system
# call, because seccomp filters kill a process that makes one they do not know.
# Since 2.4 a second list, entries 0x4e58 and 0x4e59, has records of (device, inode, offset in the
# file, address): a library that is loaded straight out of an APK, without being unpacked, is an ELF
# at an offset of the APK, and the first list cannot name it.
edit("bionic/linker/linker_phdr.cpp", [(
    "    start = ReserveWithAlignmentPadding(load_size_, kLibraryAlignment, start_alignment, &gap_start_,\n"
    "                                        &gap_size_);\n",
    "    // Nestvane: the host lists the address each file was translated for in the auxiliary vector.\n"
    "    start = nullptr;\n"
    "    {\n"
    "      struct NestvaneFile { uint64_t device, inode, address; };\n"
    "      struct NestvanePart { uint64_t device, inode, offset, address; };  // Nestvane: files and offsets\n"
    "      const NestvaneFile* files = reinterpret_cast<const NestvaneFile*>(getauxval(0x4e56));\n"
    "      const uint64_t count = getauxval(0x4e57);\n"
    "      const NestvanePart* parts = reinterpret_cast<const NestvanePart*>(getauxval(0x4e58));\n"
    "      const uint64_t part_count = getauxval(0x4e59);\n"
    "      struct stat info;\n"
    "      uint64_t address = 0;\n"
    "      if ((files != nullptr || parts != nullptr) && fstat(fd_, &info) == 0) {\n"
    "        for (uint64_t i = 0; parts != nullptr && i < part_count; ++i) {\n"
    "          if (parts[i].device != static_cast<uint64_t>(info.st_dev) || parts[i].inode != info.st_ino ||\n"
    "              parts[i].offset != static_cast<uint64_t>(file_offset_)) continue;\n"
    "          address = parts[i].address;\n"
    "          break;\n"
    "        }\n"
    "        for (uint64_t i = 0; address == 0 && file_offset_ == 0 && files != nullptr && i < count; ++i) {\n"
    "          if (files[i].device != static_cast<uint64_t>(info.st_dev) || files[i].inode != info.st_ino) continue;\n"
    "          address = files[i].address;\n"
    "          break;\n"
    "        }\n"
    "      }\n"
    "      if (address != 0) {\n"
    "        void* fixed = mmap(reinterpret_cast<void*>(address), load_size_, PROT_NONE,\n"
    "                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);\n"
    "        if (fixed != MAP_FAILED) {\n"
    "          start = fixed;\n"
    "          gap_start_ = nullptr;\n"
    "          gap_size_ = 0;\n"
    "        }\n"
    "      }\n"
    "    }\n"
    "    if (start == nullptr) {\n"
    "      start = ReserveWithAlignmentPadding(load_size_, kLibraryAlignment, start_alignment, &gap_start_,\n"
    "                                          &gap_size_);\n"
    "    }\n"),
    ('#include "linker_phdr.h"\n', '#include "linker_phdr.h"\n\n#include <sys/auxv.h>  // Nestvane\n#include <sys/stat.h>\n')],
    "Nestvane: files and offsets")

# ---------------------------------------------------------------- hand-written assembly in libraries
# BoringSSL's generated assembly uses x25-x28 as working registers. Its C implementations do not.
edit("external/boringssl/Android.bp", [(
    '''        "-DBORINGSSL_SHARED_LIBRARY",
        "-DOPENSSL_SMALL",
''', '''        "-DBORINGSSL_SHARED_LIBRARY",
        "-DOPENSSL_SMALL",
        "-DOPENSSL_NO_ASM", // Nestvane: the assembly uses registers owned by the host runtime.
''')], "Nestvane: the assembly uses registers")

# Follow-ups to the ART register lists above: both have static assertions about their length.
# The JNI compiler takes up to four scratch registers from the list. They were X22-X29; they are now
# X22, X23, X24 and X29.
edit("art/compiler/jni/quick/arm64/calling_convention_arm64.cc", [(
    "  // Use X22-X29 from native callee saves.\n  constexpr size_t kStart = 3u;\n  constexpr size_t kLength = 8u;\n",
    "  // Nestvane: use X22-X24 and X29. X25-X28 are not in the list any more.\n  constexpr size_t kStart = 3u;\n  constexpr size_t kLength = 4u;\n"),
], "Nestvane: use X22-X24 and X29")
edit("art/compiler/optimizing/fast_compiler_arm64.cc", [
    ("  vixl::aarch64::x11,\n  vixl::aarch64::x12,\n  vixl::aarch64::x13,\n  vixl::aarch64::x14,\n  vixl::aarch64::x15,\n};",
     "  vixl::aarch64::x11,\n  // Nestvane: four registers per class, to match the callee-saved list.\n};"),
    ("  vixl::aarch64::d11,\n  vixl::aarch64::d12,\n  vixl::aarch64::d13,\n  vixl::aarch64::d14,\n  vixl::aarch64::d15,\n};", "  vixl::aarch64::d11,\n};"),
    ("  vixl::aarch64::d19,\n  vixl::aarch64::d20,\n  vixl::aarch64::d21,\n  vixl::aarch64::d22,\n  vixl::aarch64::d23,\n};", "  vixl::aarch64::d19,\n};"),
], "Nestvane: four registers per class")

# TensorFlow Lite's hand-written arm64 depthwise convolution names x25-x28. GOOGLE_L4T is its own
# switch for building without that assembly.
edit("external/tensorflow/tensorflow/lite/Android.bp", [(
    '''    name: "tflite_defaults",
    vendor_available: true,
    host_supported: true,
    header_libs: [
        "tensorflow_headers",
    ],
    cflags: [
''', '''    name: "tflite_defaults",
    vendor_available: true,
    host_supported: true,
    header_libs: [
        "tensorflow_headers",
    ],
    cflags: [
        "-DGOOGLE_L4T", // Nestvane: no assembly that uses the host runtime's registers.
''')], "Nestvane: no assembly that uses")

# ruy's arm64 kernels are inline assembly whose operands and clobbers need more registers than are
# left. Its NEON paths cannot be built without them, so ruy is built with its portable C++ paths.
edit("external/ruy/ruy/platform.h", [(
    "#if (defined(__ARM_NEON) || defined(__ARM_NEON__)) && !RUY_PLATFORM_X86\n#define RUY_PLATFORM_NEON 1\n",
    "// Nestvane: the NEON kernels are assembly that does not fit in the registers left to the guest.\n"
    "#if 0\n#define RUY_PLATFORM_NEON 1\n")],
    "Nestvane: the NEON kernels")

# The same switch for TensorFlow Lite's dot-product kernels, whose assembly takes more operands
# than there are registers left. Without them it uses its NEON intrinsics.
edit_all("external/tensorflow/tensorflow/lite/kernels/internal/optimized/neon_tensor_utils.cc",
         "#ifdef __aarch64__\n", "#if defined(__aarch64__) && !defined(GOOGLE_L4T)  // Nestvane\n", 10, "!defined(GOOGLE_L4T)  // Nestvane")

# gemmlowp's arm64 kernels are assembly of the same kind. TensorFlow Lite only instantiates them
# when it is not told to use ruy for everything.
edit("external/tensorflow/tensorflow/lite/Android.bp", [(
    '        "-DGOOGLE_L4T", // Nestvane: no assembly that uses the host runtime\'s registers.\n',
    '        "-DGOOGLE_L4T", // Nestvane: no assembly that uses the host runtime\'s registers.\n'
    '        "-DTFLITE_WITH_RUY", // Nestvane: no gemmlowp kernels, which are assembly on arm64.\n')],
    "-DTFLITE_WITH_RUY")

# The static library that most users link is built from its own list of flags.
edit("external/tensorflow/tensorflow/lite/tflite_static.bp", [(
    '        "-DNAMESPACE_FOR_HASH_FUNCTIONS=farmhash",\n',
    '        "-DNAMESPACE_FOR_HASH_FUNCTIONS=farmhash",\n'
    '        "-DGOOGLE_L4T", // Nestvane: no assembly kernels, as in tflite_defaults.\n'
    '        "-DTFLITE_WITH_RUY",\n')],
    "-DGOOGLE_L4T")

# There is no JIT on the host: a method that is not compiled ahead of time runs in the interpreter
# for good. So the boot image, the mainline boot class path extension, the system server and the
# apps are compiled in full rather than by profile, and nothing is left for the device to compile.
edit_all("build/soong/java/dexpreopt_config.go", 'compilerFilter:       "speed-profile",', 'compilerFilter:       "speed", // Nestvane', 2, '"speed", // Nestvane')
edit("build/soong/java/dexpreopt_config.go", [
    ('mainlineBcpCompilerFilter := "verify"', 'mainlineBcpCompilerFilter := "speed" // Nestvane: was verify'),
    ('mainlineBcpCompilerFilter = "speed-profile"', 'mainlineBcpCompilerFilter = "speed"')],
    "Nestvane: was verify")
edit("device/generic/goldfish/64bitonly/product/sdk_phone16k_arm64.mk", [(
    "\nPRODUCT_NAME := sdk_phone16k_arm64\n",
    "\n# Nestvane: compile everything ahead of time, there is no JIT on the host.\n"
    "PRODUCT_SYSTEM_SERVER_COMPILER_FILTER := speed\nPRODUCT_DEX_PREOPT_DEFAULT_COMPILER_FILTER := speed\n"
    "\nPRODUCT_NAME := sdk_phone16k_arm64\n")],
    "Nestvane: compile everything ahead of time")

# So is the copy that the federated compute library builds, through the flex delegate.
edit("external/tensorflow/Android.bp", [(
    '        "-DTF_ANDROID_ENABLE_LOGSINK",\n',
    '        "-DTF_ANDROID_ENABLE_LOGSINK",\n'
    '        "-DGOOGLE_L4T", // Nestvane: no assembly kernels, as in tflite_defaults.\n'
    '        "-DTFLITE_WITH_RUY",\n')],
    "-DGOOGLE_L4T")

# An ART test lists every callee-saved register as clobbered by its assembly, which the compiler
# refuses for reserved ones.
edit("art/runtime/arch/stub_test.cc", [(
    '"x22", "x23", "x24", "x25", "x26", "x27", "x28", "x30",', '"x22", "x23", "x24", "x30",  // Nestvane: without x25-x28')],
    "Nestvane: without x25-x28")

# Compiled in full, the images no longer fit in the emulator's 1.8 GiB of dynamic partitions.
edit("device/generic/goldfish/64bitonly/product/sdk_phone16k_arm64.mk", [(
    "BOARD_EMULATOR_DYNAMIC_PARTITIONS_SIZE ?= $(shell expr 1800 \\* 1048576 )",
    "BOARD_EMULATOR_DYNAMIC_PARTITIONS_SIZE ?= $(shell expr 4096 \\* 1048576 )  # Nestvane: was 1800")],
    "Nestvane: was 1800")

# Cronet carries its own BoringSSL, twice, with the same assembly.
for flavour in ("stable", "tot"):
    edit("external/cronet/%s/third_party/boringssl/Android.bp" % flavour, [(
        '    name: "%s_cronet_boringssl_defaults",\n    stl: "none",\n' % flavour,
        '    name: "%s_cronet_boringssl_defaults",\n    stl: "none",\n'
        '    cflags: ["-DOPENSSL_NO_ASM"], // Nestvane: the assembly uses registers owned by the host runtime.\n'
        '    asflags: ["-DOPENSSL_NO_ASM"],\n' % flavour)],
        "Nestvane: the assembly uses registers")

# ---------------------------------------------------------------- behaviour of the guest (1.16)
# The guest has no Wi-Fi hardware: its Wi-Fi service only reports that Wi-Fi is off, but apps,
# Settings and the system server's own services expect it to exist. Taken through the boot with the
# other services it costs about 0.3 s, so where ro.nestvane.late_wifi is set the Wi-Fi services are
# created with the others but go through the boot phases, and are told of the user, once the boot
# has completed. Without the property (the reference emulator) nothing changes.
SSM = "frameworks/base/services/core/java/com/android/server/SystemServiceManager.java"
edit(SSM, [
    ("    /** Disallow starting new services after this call. */\n",
     "    // Nestvane: see experiments/aosp/patch.py in the Nestvane repository.\n"
     "    private final boolean mLateWifi =\n"
     "            android.os.SystemProperties.getBoolean(\"ro.nestvane.late_wifi\", false);\n"
     "    private volatile boolean mLateStarted;\n"
     "\n"
     "    private boolean isLate(SystemService service) {\n"
     "        return mLateWifi && !mLateStarted\n"
     "                && service.getClass().getName().startsWith(\"com.android.server.wifi.\");\n"
     "    }\n"
     "\n"
     "    private void startLateServices() {\n"
     "        final ArrayList<SystemService> late = new ArrayList<>();\n"
     "        for (int i = 0; i < mServices.size(); i++) {\n"
     "            if (isLate(mServices.get(i))) late.add(mServices.get(i));\n"
     "        }\n"
     "        mLateStarted = true;\n"
     "        final TargetUser user;\n"
     "        synchronized (mTargetUsers) {\n"
     "            user = mCurrentUser;\n"
     "        }\n"
     "        final boolean unlocked = user != null && LocalServices.getService(UserManagerInternal.class)\n"
     "                .isUserUnlockingOrUnlocked(user.getUserIdentifier());\n"
     "        final int[] phases = {SystemService.PHASE_WAIT_FOR_DEFAULT_DISPLAY,\n"
     "                SystemService.PHASE_WAIT_FOR_SENSOR_SERVICE,\n"
     "                SystemService.PHASE_LOCK_SETTINGS_READY,\n"
     "                SystemService.PHASE_SYSTEM_SERVICES_READY,\n"
     "                SystemService.PHASE_DEVICE_SPECIFIC_SERVICES_READY,\n"
     "                SystemService.PHASE_ACTIVITY_MANAGER_READY,\n"
     "                SystemService.PHASE_THIRD_PARTY_APPS_CAN_START,\n"
     "                SystemService.PHASE_BOOT_COMPLETED};\n"
     "        for (SystemService service : late) {\n"
     "            final String name = service.getClass().getName();\n"
     "            try {\n"
     "                for (int phase : phases) {\n"
     "                    if (phase <= mCurrentPhase) service.onBootPhase(phase);\n"
     "                }\n"
     "                if (user != null && service.isUserSupported(user)) {\n"
     "                    service.onUserStarting(user);\n"
     "                    if (unlocked) {\n"
     "                        service.onUserUnlocking(user);\n"
     "                        service.onUserUnlocked(user);\n"
     "                    }\n"
     "                }\n"
     "                Slog.i(TAG, \"Started late: \" + name);\n"
     "            } catch (RuntimeException e) {\n"
     "                Slog.e(TAG, \"Starting late: \" + name, e);\n"
     "            }\n"
     "        }\n"
     "    }\n"
     "\n"
     "    /** Disallow starting new services after this call. */\n"),
    ("                final SystemService service = mServices.get(i);\n"
     "                if (!Flags.parallelizeOnbootphase() || service.getBootPhaseSerial(mCurrentPhase)) {\n",
     "                final SystemService service = mServices.get(i);\n"
     "                if (isLate(service)) continue;\n"
     "                if (!Flags.parallelizeOnbootphase() || service.getBootPhaseSerial(mCurrentPhase)) {\n"),
    ("            final String serviceName = service.getClass().getName();\n"
     "            boolean supported = service.isUserSupported(curUser);\n",
     "            final String serviceName = service.getClass().getName();\n"
     "            if (isLate(service)) continue;\n"
     "            boolean supported = service.isUserSupported(curUser);\n"),
    ("        if (phase == SystemService.PHASE_BOOT_COMPLETED) {\n"
     "            final long totalBootTime",
     "        if (phase == SystemService.PHASE_BOOT_COMPLETED) {\n"
     "            if (mLateWifi) {\n"
     "                new android.os.Handler(android.os.Looper.getMainLooper())\n"
     "                        .postDelayed(this::startLateServices, 3000);\n"
     "            }\n"
     "            final long totalBootTime")],
    "ro.nestvane.late_wifi")

# The home screen follows the device's rotation on a phone too. Launcher3 only does so on a large
# screen; the setting that allowed it on phones is gone. Auto-rotate being off still holds it still.
edit("packages/apps/Launcher3/src/com/android/launcher3/states/RotationHelper.java", [(
    "            activityFlags = SCREEN_ORIENTATION_NOSENSOR;\n",
    "            activityFlags = SCREEN_ORIENTATION_UNSPECIFIED;  // Nestvane: was NOSENSOR\n")],
    "Nestvane: was NOSENSOR")

# At a tablet's density the taskbar's buttons are told where the recents button is before the
# taskbar's controllers are set, and the launcher stops as it starts.
edit("packages/apps/Launcher3/quickstep/src/com/android/launcher3/taskbar/TaskbarNavButtonController.java", [(
    "        if (cueBarAceMigration() && mControllers.cueBarController != null) {\n"
    "            mControllers.cueBarController.onRecentsButtonLayoutChanged(bounds);\n",
    "        if (cueBarAceMigration() && mControllers != null  // Nestvane: not set yet at the first layout\n"
    "                && mControllers.cueBarController != null) {\n"
    "            mControllers.cueBarController.onRecentsButtonLayoutChanged(bounds);\n")],
    "Nestvane: not set yet at the first layout")

# On a large screen the home screen puts its search box where the icons of the bottom row are (seen
# on an iPad Air with the tablet layout: over their upper edge in landscape, over half of them in
# portrait). The box of this build opens nothing useful, so on a large screen it is given no size.
edit("packages/apps/Launcher3/src/com/android/launcher3/Hotseat.java", [(
    "        mQsb.layout(left, top, right, bottom);\n",
    "        if (dp.getDeviceProperties().isLargeScreen()) {  // Nestvane: no search box over the icons\n"
    "            mQsb.layout(0, 0, 0, 0);\n"
    "            return;\n"
    "        }\n"
    "        mQsb.layout(left, top, right, bottom);\n")],
    "Nestvane: no search box over the icons")

# The image's codec service for an emulator hands H.264 and HEVC streams to the host (the phone's
# decoders, runtime/GuestVideo.hpp). It can have the host draw a picture into a colour buffer or take
# it as bytes; the host here only gives bytes, so the service always asks for them.
# VP8 and VP9 the same since 2.4 (the host decodes VP9 where iOS has a decoder for it).
for codec, name in (("avc", "Avc"), ("hevc", "Hevc"), ("vpx", "Vpx")):
    edit("device/generic/goldfish/codecs/c2/decoders/%sdec/C2Goldfish%sDec.cpp" % (codec, name), [(
        "                mEnableAndroidNativeBuffers = true;\n",
        "                mEnableAndroidNativeBuffers = false;  // Nestvane: the host gives bytes\n")],
        "Nestvane: the host gives bytes")

# The codec service shares 32 MiB with the host and stops if it cannot have them. Its second 16 MiB
# are only where the decoders after the first keep their parameters; with half of it the first decoder
# still has room for a 3840x2160 picture, and the others start in the first 16 MiB.
edit("device/generic/goldfish/codecs/c2/decoders/base/goldfish_media_utils.cpp", [
    ("            int slot = search_order[i];\n",
     "            int slot = search_order[i];\n"
     "            if (slot >= 16) continue;  // Nestvane: the block is 16 MiB\n"),
    ("    static constexpr size_t kOutputSizeBytes = 4096 * 4096; // 16M\n",
     "    static constexpr size_t kOutputSizeBytes = 0;\n")],
    "Nestvane: the block is 16 MiB")

# ---------------------------------------------------------------- signature spoofing (1.26)
# microG, which the person installs, stands in for Google's services and has to be seen with their
# signature. As in LineageOS: an app holding android.permission.FAKE_PACKAGE_SIGNATURE, a dangerous
# permission the person grants, that names a signature in its "fake-signature" meta-data is reported
# with that signature. Nothing is spoofed for an app without the grant. The permission is declared by
# a small app of the image (fixtures/permissions in the Nestvane repository), not by the framework's
# manifest: there it would become a field of android.Manifest, in framework.jar, and the boot image
# and all compiled code would have to be built again.
CE = "frameworks/base/services/core/java/com/android/server/pm/ComputerEngine.java"
edit(CE, [
    ("            if (packageInfo == null) {\n"
     "                return null;\n"
     "            }\n"
     "\n"
     "            packageInfo.packageName = packageInfo.applicationInfo.packageName =",
     "            if (packageInfo == null) {\n"
     "                return null;\n"
     "            }\n"
     "            fakeSignature(p, ps, packageInfo, flags, userId);  // Nestvane\n"
     "\n"
     "            packageInfo.packageName = packageInfo.applicationInfo.packageName ="),
    ("    public final PackageInfo generatePackageInfo(PackageStateInternal ps,\n",
     "    // Nestvane: see experiments/aosp/patch.py in the Nestvane repository.\n"
     "    private static final String FAKE_PACKAGE_SIGNATURE =\n"
     "            \"android.permission.FAKE_PACKAGE_SIGNATURE\";\n"
     "\n"
     "    private void fakeSignature(AndroidPackage p, PackageStateInternal ps, PackageInfo info,\n"
     "            long flags, int userId) {\n"
     "        if ((flags & (PackageManager.GET_SIGNATURES\n"
     "                | PackageManager.GET_SIGNING_CERTIFICATES)) == 0) return;\n"
     "        final android.os.Bundle metaData = p.getMetaData();\n"
     "        final String fake = metaData == null ? null : metaData.getString(\"fake-signature\");\n"
     "        if (fake == null || !p.getRequestedPermissions().contains(FAKE_PACKAGE_SIGNATURE)) return;\n"
     "        if (mPermissionManager.checkUidPermission(UserHandle.getUid(userId, ps.getAppId()),\n"
     "                FAKE_PACKAGE_SIGNATURE, Context.DEVICE_ID_DEFAULT)\n"
     "                != PackageManager.PERMISSION_GRANTED) return;\n"
     "        try {\n"
     "            final Signature[] signatures = {new Signature(fake)};\n"
     "            if ((flags & PackageManager.GET_SIGNATURES) != 0) info.signatures = signatures;\n"
     "            if ((flags & PackageManager.GET_SIGNING_CERTIFICATES) != 0) {\n"
     "                info.signingInfo = new SigningInfo(new SigningDetails(signatures,\n"
     "                        SigningDetails.SignatureSchemeVersion.SIGNING_BLOCK_V3, null, null));\n"
     "            }\n"
     "        } catch (RuntimeException e) {\n"
     "            Slog.w(TAG, \"fake-signature of \" + p.getPackageName() + \" is not a signature\", e);\n"
     "        }\n"
     "    }\n"
     "\n"
     "    public final PackageInfo generatePackageInfo(PackageStateInternal ps,\n")],
    "Nestvane: see experiments/aosp/patch.py")
