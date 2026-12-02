"""lldb command `jitserve`: keeps the attached process running and answers `brk #0xf00d`
(x16 = 1: prepare the region x0..x0+x1 by writing one byte into each 16 KiB page; x16 = 0: detach).
With argument `plain`, detaches as soon as the process is attached (the pre-TXM route)."""
import time
import lldb

BRK = 0xD43E01A0
PAGE = 0x4000


def jitserve(debugger, command, result, internal_dict):
    target = debugger.GetSelectedTarget()
    process = target.GetProcess()
    debugger.SetAsync(False)
    if command.strip() == "plain":
        print("[serve] attached; detaching right away")
        process.Detach()
        return
    deadline = time.time() + 900
    while time.time() < deadline:
        error = process.Continue()
        state = process.GetState()
        if state in (lldb.eStateExited, lldb.eStateDetached, lldb.eStateCrashed):
            print("[serve] process state %d, done" % state)
            return
        if state != lldb.eStateStopped:
            continue
        thread = process.GetSelectedThread()
        for candidate in process:
            if candidate.GetStopReason() in (lldb.eStopReasonException, lldb.eStopReasonBreakpoint, lldb.eStopReasonSignal):
                thread = candidate
                break
        frame = thread.GetFrameAtIndex(0)
        pc = frame.GetPC()
        e = lldb.SBError()
        word = process.ReadUnsignedFromMemory(pc, 4, e)
        if word != BRK:
            print("[serve] stop not ours at 0x%x (%s)" % (pc, thread.GetStopDescription(200)))
            continue
        command_value = frame.FindRegister("x16").GetValueAsUnsigned()
        if command_value == 1:
            start = frame.FindRegister("x0").GetValueAsUnsigned()
            length = frame.FindRegister("x1").GetValueAsUnsigned()
            first = start & ~(PAGE - 1)
            pages = (start + length - first + PAGE - 1) // PAGE
            began = time.time()
            failed = 0
            for index in range(pages):
                e = lldb.SBError()
                process.WriteMemory(first + index * PAGE, b"\x69", e)
                if not e.Success():
                    failed += 1
            print("[serve] prepared %d pages (%d MiB) in %.2f s, %d writes failed" %
                  (pages, pages * PAGE >> 20, time.time() - began, failed))
            frame.FindRegister("x0").SetValueFromCString("0x%x" % start)
            frame.SetPC(pc + 4)
        elif command_value == 0:
            frame.SetPC(pc + 4)
            print("[serve] detach requested; detaching")
            process.Detach()
            return
        else:
            print("[serve] unknown command %d" % command_value)
            frame.SetPC(pc + 4)
    print("[serve] timed out")


def __lldb_init_module(debugger, internal_dict):
    debugger.HandleCommand("command script add -f serve.jitserve jitserve")
