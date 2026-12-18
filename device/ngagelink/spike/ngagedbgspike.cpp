// ngagedbgspike.exe: hardware test for the ngage-link debug stub (design
// phase 0, assumptions A7 and A12).  Not installed by the SIS.
//
// It answers, on a real N-Gage, the questions the in-app debug stub depends on:
//   1. Does RThread::SetExceptionHandler catch an undefined instruction
//      (0xE7F001F0, the breakpoint the stub plants) and a data abort?
//   2. Where does Symbian 6.1 keep the registers of the faulting code while the
//      handler runs, and does changing the saved pc there resume elsewhere?
//   3. May a program write to its own code (to plant breakpoints)?
//   4. What does RThread::Context return for a suspended thread?
//
// Run:  ngage-link run build/ngagelink/ngagedbgspike.exe
//       ngage-link get E:\ngage-link\spike.log
// The exit reason is a bit mask of the tests that passed (all 31 = 0x1F).
#include <e32std.h>
#include <e32base.h>
#include <e32hal.h>
#include <f32file.h>

extern "C" {
// filled in by the exception handler (kept minimal: no allocation, no files there)
volatile TUint32 g_entry[16];         // r0..r15 as the handler is entered
volatile TUint32 g_stack[160];        // stack words above the handler's frame
volatile TUint32 g_stack_base;        // address of g_stack[0]
volatile TInt g_hits;
volatile TInt g_type;
volatile TUint32 g_code_addr, g_data_addr;
volatile TInt g_ctx_index = -1;       // index in g_stack where the saved pc was found
volatile TUint32 g_resume;            // pc to continue at, 0 = re-execute
volatile TUint32 g_victim_orig;       // original first word of Victim, restored on a hit
volatile TUint32 *g_victim_addr;
void SpikeHandlerAsm(TExcType);
void SpikeUndef(void);
void SpikeUndefEnd(void);
void SpikeAbort(void);
void SpikeAbortEnd(void);
void SpikeStore(TUint32 *aAddr, TUint32 aValue);
void SpikeStoreInsn(void);
void SpikeStoreEnd(void);
int Victim(void);
}

// r0..r12 hold 0x10, 0x20, ... 0xD0 when the breakpoint is hit, so the saved
// register block is easy to recognise in the stack dump.
asm(
"	.text\n"
"	.align 2\n"
"	.global SpikeUndef\n"
"SpikeUndef:\n"
"	stmfd sp!, {r0-r12, lr}\n"
"	mov r0, #0x10\n	mov r1, #0x20\n	mov r2, #0x30\n	mov r3, #0x40\n"
"	mov r4, #0x50\n	mov r5, #0x60\n	mov r6, #0x70\n	mov r7, #0x80\n"
"	mov r8, #0x90\n	mov r9, #0xA0\n	mov r10, #0xB0\n	mov r11, #0xC0\n"
"	mov r12, #0xD0\n"
"	.word 0xE7F001F0\n"
"	.global SpikeUndefEnd\n"
"SpikeUndefEnd:\n"
"	ldr r12, =g_after\n"
"	stmia r12, {r0-r11}\n"
"	ldmfd sp!, {r0-r12, pc}\n"
"	.global SpikeAbort\n"
"SpikeAbort:\n"
"	stmfd sp!, {r0-r12, lr}\n"
"	mov r0, #0xF0000000\n	mov r4, #0x50\n	mov r5, #0x60\n"
"	ldr r1, [r0]\n"
"	.global SpikeAbortEnd\n"
"SpikeAbortEnd:\n"
"	ldmfd sp!, {r0-r12, pc}\n"
"	.global SpikeStore\n"
"SpikeStore:\n"
"	.global SpikeStoreInsn\n"
"SpikeStoreInsn:\n"
"	str r1, [r0]\n"
"	.global SpikeStoreEnd\n"
"SpikeStoreEnd:\n"
"	mov pc, lr\n"
"	.global Victim\n"
"Victim:\n"
"	mov r0, #42\n"
"	mov pc, lr\n"
// handler entry: record every register first, then the C++ part
"	.global SpikeHandlerAsm\n"
"SpikeHandlerAsm:\n"
"	stmfd sp!, {r0-r3, r12, lr}\n"
"	ldr r12, =g_entry\n"
"	stmia r12, {r0-r11}\n"
"	ldr r1, [sp, #16]\n	str r1, [r12, #48]\n"
"	add r1, sp, #24\n	str r1, [r12, #52]\n"
"	ldr r1, [sp, #20]\n	str r1, [r12, #56]\n"
"	str pc, [r12, #60]\n"
"	bl SpikeHandlerC\n"
"	ldmfd sp!, {r0-r3, r12, pc}\n"
"	.ltorg\n"
);

extern "C" {
volatile TUint32 g_lo, g_hi;          // code range of the current test
volatile TUint32 g_after[12];         // r0..r11 after resuming at SpikeUndefEnd
volatile TUint32 g_frame;             // r13 from Context(): the kernel's saved cpsr, r0, r1, r2, pc
volatile TUint32 g_regs[17];          // the faulting registers r0..r15, cpsr as the stub would see them
volatile TInt g_patch_regs;           // test: change r0 and r4 before resuming
volatile TInt g_write_err;
volatile TInt g_stage;                // how far the handler got
volatile TInt g_excinfo_err, g_exc_id;
volatile TUint8 g_ctx[256];           // RThread().Context() taken inside the handler
volatile TInt g_ctx_len;
volatile TInt g_marker_index = -1;    // index in g_stack of r4=0x50, r5=0x60 next to each other
}

extern "C" {
volatile TInt g_use_context;          // test 6: also call RThread().Context() in the handler
volatile TUint32 g_ctx32[64];
}

// The handler finds the faulting registers without any system call: euser's
// exception trampoline leaves the kernel's frame {cpsr, r0, r1, r2, pc} at a
// fixed distance above the sp the handler is entered with (0x88 in spike 2
// and 3), with r3..r12, r14 saved right below it.  The frame is checked by its
// cpsr (user mode, no stray bits) and searched for if it is not at 0x88.
extern "C" void SpikeHandlerC(TExcType aType)
{
    TInt i;
    volatile TUint32 *f = 0;
    volatile TUint32 *entry_sp = (volatile TUint32 *)g_entry[13];
    g_hits++;
    g_type = aType;
    g_stage = 1;
    g_stack_base = (TUint32)entry_sp;
    // only 40 words: the test threads' 8 KB stacks end right above the frame,
    // and reading past the end of a stack was what crashed spikes 2 to 5
    for (i = 0; i < 40; i++)
        g_stack[i] = entry_sp[i];
    g_stage = 2;
    if ((entry_sp[0x88 / 4] & 0x0FFFFFFFu) == 0x10)
        f = entry_sp + 0x88 / 4;
    else
        for (i = 12; i < 35 && !f; i++)
            if ((entry_sp[i] & 0x0FFFFFFFu) == 0x10 && (entry_sp[i + 4] & 3) == 0 && entry_sp[i + 4] > 0x1000)
                f = entry_sp + i;
    g_stage = 3;
    if (!f)
        User::Exit(0x300);
    g_frame = (TUint32)f;
    g_ctx_index = f - entry_sp;
    for (i = 3; i <= 12; i++)
        g_regs[i] = f[i - 14];          // r3 at f[-11] ... r12 at f[-2]
    g_regs[14] = f[-1];
    g_regs[16] = f[0];
    g_regs[0] = f[1];
    g_regs[1] = f[2];
    g_regs[2] = f[3];
    g_regs[15] = f[4];
    g_regs[13] = (TUint32)(f + 5);
    g_stage = 4;
    if (g_use_context) {
        TBuf8<256> ctx;
        RThread().Context(ctx);
        g_ctx_len = ctx.Length();
        for (i = 0; i < ctx.Length() / 4 && i < 64; i++)
            g_ctx32[i] = ((const TUint32 *)ctx.Ptr())[i];
        g_stage = 5;
    }
    if (g_victim_addr && f[4] == (TUint32)g_victim_addr) {
        // a breakpoint planted in writable code: put the original instruction
        // back and return, which re-executes it
        *g_victim_addr = g_victim_orig;
        User::IMB_Range((TAny *)g_victim_addr, (TAny *)(g_victim_addr + 1));
        g_stage = 6;
        if (g_hits < 3)
            return;
    }
    if (g_patch_regs) {
        f[1] = 0x5678;                  // r0
        f[-10] = 0x1234;                // r4
    }
    if (g_resume && g_hits < 3) {
        f[4] = g_resume;
        g_stage = 7;
        return;
    }
    User::Exit(0x100);                  // cannot resume: end this test thread instead of looping
}

// ------------------------------------------------------------------ log file

static RFs gFs;
static RFile gLog;

static void Log(TRefByValue<const TDesC8> aFmt, ...)
{
    TBuf8<256> b;
    VA_LIST list;
    VA_START(list, aFmt);
    b.FormatList(aFmt, list);
    b.Append(_L8("\r\n"));
    gLog.Write(b);
    gLog.Flush();
}

static void LogWords(const char *aWhat, volatile TUint32 *aWords, TInt aCount, TUint32 aBase)
{
    TInt i;
    Log(_L8("%s:"), aWhat);
    for (i = 0; i < aCount; i += 4)
        Log(_L8("  %08x: %08x %08x %08x %08x"), aBase + i * 4, aWords[i], i + 1 < aCount ? aWords[i + 1] : 0,
            i + 2 < aCount ? aWords[i + 2] : 0, i + 3 < aCount ? aWords[i + 3] : 0);
}

static TInt Spinner(TAny *)
{
    volatile TInt n = 0;
    for (;;)
        n++;
}

static TInt UndefTest(TAny *)
{
    RThread().SetExceptionHandler(SpikeHandlerAsm, 0xFFFFFFFFu);
    SpikeUndef();
    return 1;
}

static TInt AbortTest(TAny *)
{
    RThread().SetExceptionHandler(SpikeHandlerAsm, 0xFFFFFFFFu);
    SpikeAbort();
    return 1;
}

static TInt CodeTest(TAny *)
{
    TUint32 *code = (TUint32 *)Victim;
    RThread().SetExceptionHandler(SpikeHandlerAsm, 0xFFFFFFFFu);
    g_victim_orig = *code;
    TUint32 bp = 0xE7F001F0u;
    TPtr8 des((TUint8 *)code, 0, 4);
    TRAPD(err, RThread().WriteL(&des, TPtrC8((const TUint8 *)&bp, 4), 0));
    g_write_err = err;
    if (*code != 0xE7F001F0u)
        return 2;                      // not writable
    User::IMB_Range(code, code + 1);
    g_hits = 0;
    g_resume = 0;
    g_lo = (TUint32)Victim;
    g_hi = (TUint32)Victim + 8;
    g_victim_addr = code;
    TInt r = Victim();
    g_victim_addr = 0;
    return r == 42 ? 1 : 3;
}

// Runs one test in its own thread, so a test that cannot resume ends only its thread.
static TInt RunInThread(const TDesC &aName, TThreadFunction aFn, TExitType &aType, TInt &aReason)
{
    RThread t;
    TRequestStatus st;
    TInt r = t.Create(aName, aFn, 0x2000, NULL, NULL);
    if (r != KErrNone)
        return r;
    t.Logon(st);
    t.Resume();
    RTimer timer;
    TRequestStatus ts;
    timer.CreateLocal();
    timer.After(ts, 5000000);
    User::WaitForRequest(st, ts);
    if (st == KRequestPending) {
        t.Kill(0x200);
        User::WaitForRequest(st);
    } else {
        timer.Cancel();
        User::WaitForRequest(ts);
    }
    timer.Close();
    aType = t.ExitType();
    aReason = t.ExitReason();
    t.Close();
    return KErrNone;
}

static TInt CodeChunkTest(TAny *)
{
    // a chunk the program may write code into (meant for JIT compilers)
    RChunk c;
    TInt r = c.CreateLocalCode(0x1000, 0x1000);
    if (r != KErrNone)
        return 10 + (-r);
    TUint32 *p = (TUint32 *)c.Base();
    p[0] = 0xE3A0002A;                  // mov r0, #42
    p[1] = 0xE1A0F00E;                  // mov pc, lr
    User::IMB_Range(p, p + 2);
    TInt (*fn)() = (TInt (*)())p;
    r = fn();
    if (r != 42) {
        c.Close();
        return 3;
    }
    // now a breakpoint in that code: caught, restored, re-executed
    RThread().SetExceptionHandler(SpikeHandlerAsm, 0xFFFFFFFFu);
    g_hits = 0;
    g_resume = 0;
    g_victim_orig = p[0];
    g_victim_addr = p;
    p[0] = 0xE7F001F0u;
    User::IMB_Range(p, p + 2);
    r = fn();
    g_victim_addr = 0;
    c.Close();
    return r == 42 && g_hits == 1 ? 1 : 4;
}

static void ListChunks(TUint32 aCode)
{
    TFindChunk find(_L("*"));
    TFullName name;
    TInt n = 0;
    while (find.Next(name) == KErrNone && n < 60) {
        RChunk c;
        TBuf8<160> n8;
        n8.Copy(name.Left(120));
        if (c.Open(find) == KErrNone) {
            TUint32 base = (TUint32)c.Base();
            Log(_L8("  chunk %S base=%08x size=%x max=%x%s"), &n8, base, c.Size(), c.MaxSize(),
                aCode >= base && aCode < base + (TUint32)c.MaxSize() ? " <- our code" : "");
            c.Close();
        } else {
            Log(_L8("  chunk %S (cannot open)"), &n8);
        }
        n++;
    }
}

static void LogHit2(void)
{
    Log(_L8("  hits=%d type=%d excinfo=%d id=%d code=%08x data=%08x code-in-stack=%d markers-in-stack=%d"),
        g_hits, g_type, g_excinfo_err, g_exc_id, g_code_addr, g_data_addr, g_ctx_index, g_marker_index);
    LogWords("  registers at handler entry r0..r15", g_entry, 16, 0);
    Log(_L8("  RThread().Context() in the handler: %d bytes"), g_ctx_len);
    LogWords("  context", g_ctx32, g_ctx_len / 4, 0);
    g_ctx_len = 0;
    Log(_L8("  frame=%08x (stack index %d) handler stage %d"), g_frame, g_ctx_index, g_stage);
    g_stage = 0;
    LogWords("  faulting registers r0..r15, cpsr", g_regs, 17, 0);
    LogWords("  stack above the handler", g_stack, 40, g_stack_base);
}

static TInt RunTests()
{
    TInt passed = 0;
    TExitType et;
    TInt reason, r;

    Log(_L8("ngagedbgspike 6"));
    g_ctx_len = 0;
    Log(_L8("SpikeUndef=%08x SpikeUndefEnd=%08x SpikeAbort=%08x SpikeAbortEnd=%08x Victim=%08x"),
        (TUint32)SpikeUndef, (TUint32)SpikeUndefEnd, (TUint32)SpikeAbort, (TUint32)SpikeAbortEnd,
        (TUint32)Victim);

    // 1. undefined instruction (the stub's ARM breakpoint)
    g_hits = 0;
    g_lo = (TUint32)SpikeUndef;
    g_hi = (TUint32)SpikeUndefEnd;
    g_resume = (TUint32)SpikeUndefEnd;
    g_patch_regs = 1;
    r = RunInThread(_L("spike1"), UndefTest, et, reason);
    g_patch_regs = 0;
    Log(_L8("test 1 undefined instruction: create=%d exit type=%d reason=%d"), r, et, reason);
    LogHit2();
    LogWords("  registers after resuming r0..r11 (r0 should be 5678, r4 1234)", g_after, 12, 0);
    if (g_hits >= 1 && g_type == EExcInvalidOpCode)
        passed |= 1;
    if (et == EExitKill && reason == 1)
        passed |= 2;

    // 2. data abort (a crash in the app)
    g_hits = 0;
    g_ctx_len = 0;
    g_lo = (TUint32)SpikeAbort;
    g_hi = (TUint32)SpikeAbortEnd;
    g_resume = (TUint32)SpikeAbortEnd;
    r = RunInThread(_L("spike2"), AbortTest, et, reason);
    Log(_L8("test 2 data abort: create=%d exit type=%d reason=%d"), r, et, reason);
    LogHit2();
    if (g_hits >= 1)
        passed |= 4;

    // 3. write to our own code and hit a planted breakpoint
    g_hits = 0;
    g_ctx_len = 0;
    g_lo = (TUint32)SpikeStore;
    g_hi = (TUint32)SpikeStoreEnd;
    g_resume = (TUint32)SpikeStoreEnd;
    r = RunInThread(_L("spike3"), CodeTest, et, reason);
    Log(_L8("test 3 code write: create=%d exit type=%d reason=%d (1 = breakpoint hit and resumed, "
            "2 = code not writable, 3 = wrong result) word now %08x"), r, et, reason, *(TUint32 *)Victim);
    Log(_L8("  WriteL error %d"), g_write_err);
    LogHit2();
    if (et == EExitKill && reason == 1)
        passed |= 8;

    r = RunInThread(_L("spike5"), CodeChunkTest, et, reason);
    Log(_L8("test 5 code chunk: create=%d exit type=%d reason=%d (1 = runs code written at run time and a breakpoint planted there, 4 = breakpoint failed)"),
        r, et, reason);
    LogHit2();
    if (et == EExitKill && reason == 1)
        passed |= 32;

    // 6. like test 1, but also calling RThread().Context() inside the handler
    g_hits = 0;
    g_lo = (TUint32)SpikeUndef;
    g_hi = (TUint32)SpikeUndefEnd;
    g_resume = (TUint32)SpikeUndefEnd;
    g_use_context = 1;
    r = RunInThread(_L("spike6"), UndefTest, et, reason);
    g_use_context = 0;
    Log(_L8("test 6 breakpoint with Context() in the handler: create=%d exit type=%d reason=%d"), r, et, reason);
    LogHit2();
    if (et == EExitKill && reason == 1)
        passed |= 64;



    // 4. registers of a suspended thread
    {
        RThread t;
        r = t.Create(_L("spikespin"), Spinner, 0x1000, NULL, NULL);
        Log(_L8("test 4 thread create -> %d"), r);
        if (r == KErrNone) {
            t.Resume();
            User::After(200000);
            t.Suspend();
            TBuf8<256> ctx;
            t.Context(ctx);
            Log(_L8("  Context() returned %d bytes, Spinner=%08x"), ctx.Length(), (TUint32)Spinner);
            LogWords("  context", (volatile TUint32 *)ctx.Ptr(), ctx.Length() / 4, 0);
            if (ctx.Length() >= 64)
                passed |= 16;
            t.Kill(0);
            t.Close();
        }
    }
    Log(_L8("passed mask %d of 127"), passed);
    return passed;
}

GLDEF_C TInt E32Main()
{
    TInt passed = 0;
    if (gFs.Connect() == KErrNone) {
        gFs.MkDirAll(_L("E:\\ngage-link\\"));
        if (gLog.Replace(gFs, _L("E:\\ngage-link\\spike.log"), EFileWrite | EFileShareAny) != KErrNone)
            gLog.Replace(gFs, _L("C:\\spike.log"), EFileWrite | EFileShareAny);
        passed = RunTests();
        gLog.Close();
        gFs.Close();
    }
    User::Exit(passed);
    return passed;
}
