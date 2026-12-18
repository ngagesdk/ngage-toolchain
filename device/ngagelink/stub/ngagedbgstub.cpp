/*
 * The ngage-link debug stub, linked into Debug builds of .exe programs.
 *
 * crt0 (runtime/crt/crt0_exe.c) calls __ngage_debugstub_start() first.  When
 * the agent has not asked to debug this process it returns at once and the
 * program runs as usual.  Otherwise it:
 *
 *  1. copies the program's code into a chunk the program may write
 *     (RChunk::CreateLocalCode): the N-Gage does not let a program write to
 *     its loaded code, and breakpoints are planted by writing to code;
 *  2. re-applies the E32 image's relocations (read from the .exe file) so
 *     that the copy and the static data point into the copy;
 *  3. installs an exception handler on the main thread, starts a helper
 *     thread that answers the debugger through the agent, reports "stopped
 *     at start" and waits;
 *  4. returns the copy of the rest of the start-up code, which crt0 calls:
 *     from then on the program runs from the copy.
 *
 * Breakpoints are undefined instructions (0xE7F001F0 ARM, 0xDE01 Thumb)
 * written by the debugger.  An exception stops the thread inside its handler:
 * the handler reads the registers from the frame the kernel left on the
 * thread's stack, reports the stop and waits; on resume it writes the
 * (possibly changed) registers back and returns, which continues the thread.
 * Frame layout, found on a real N-Gage (device/ngagelink/spike):
 *   handler entry sp + 0x88:  cpsr, r0, r1, r2, pc   (the kernel's frame)
 *   just below it:            r3 .. r12, lr          (saved by euser)
 *   the thread's sp was:      the frame + 20 bytes
 *
 * Built with the GCC2 backend like the agent; no writable static data is
 * needed by callers, but the stub itself keeps its state in one global.
 */
#include <e32std.h>
#include <e32base.h>
#include <f32file.h>

#include "../src/ngagedbg.h"

extern "C" {
void *__ngage_debugstub_start(void *aContinue);
void NglDbgHandlerAsm(TExcType aType);
void NglDbgHandlerC(TExcType aType, TUint32 *aEntrySp);
TInt NglSafeCopy(TAny *aDst, const TAny *aSrc, TInt aLen);
void NglSafeCopyFault(void);
void NglSafeCopyEnd(void);
int _E32Startup(void);
}

// The handler entry records the sp it was called with (the frame is found
// from it) and passes it to the C++ part.  NglSafeCopy is the only code that
// touches memory named by the debugger; a fault in it returns -1.
asm(
"	.text\n"
"	.align 2\n"
"	.global NglDbgHandlerAsm\n"
"NglDbgHandlerAsm:\n"
"	mov r1, sp\n"
"	stmfd sp!, {r4-r11, lr}\n"
"	bl NglDbgHandlerC\n"
"	ldmfd sp!, {r4-r11, pc}\n"
"	.global NglSafeCopy\n"
"NglSafeCopy:\n"
"	subs r2, r2, #1\n"
"	bmi 1f\n"
"	ldrb r3, [r1], #1\n"
"	strb r3, [r0], #1\n"
"	b NglSafeCopy\n"
"1:\n"
"	mov r0, #0\n"
"	mov pc, lr\n"
"	.global NglSafeCopyFault\n"
"NglSafeCopyFault:\n"
"	mvn r0, #0\n"
"	mov pc, lr\n"
"	.global NglSafeCopyEnd\n"
"NglSafeCopyEnd:\n"
);

// E32 image header fields (see python/ngage/e32image.py)
const TInt KHdrCodeSize = 48;
const TInt KHdrDataSize = 52;
const TInt KHdrBssSize = 68;
const TInt KHdrEntry = 72;
const TInt KHdrCodeBase = 76;
const TInt KHdrDataBase = 80;
const TInt KHdrCodeRelocs = 112;
const TInt KHdrDataRelocs = 116;
const TInt KHdrSize = 124;

const TInt KFrameOffset = 0x88;       // handler entry sp -> kernel frame
const TUint32 KExceptionsDebugged = ~(KExceptionKill | KExceptionUserInterrupt);

struct TStop
    {
    volatile TInt iStopped;           // a thread waits in the handler (or is suspended)
    TBool iSuspended;                 // stopped by RThread::Suspend, not by an exception
    TUint32 iTid;
    TUint32 iReason;
    volatile TUint32 *iFrame;         // the kernel's frame, NULL when suspended
    TUint32 iRegs[17];                // r0..r15, cpsr
    };

struct TStub
    {
    RChunk iBoxChunk;
    TNlDbgBox *iBox;
    RSemaphore iToStub;
    RSemaphore iToAgent;
    RSemaphore iGo;                   // the stopped thread waits on this
    RCriticalSection iSendLock;
    RChunk iCode;                     // the writable copy of the program's code
    TUint32 iOldCode, iNewCode, iCodeSize, iCodeLink;
    TUint32 iDataRun, iDataLink, iDataSize;
    TUint32 iMainTid;
    RThread iMain;                    // handle valid in the helper thread
    TStop iStop;
    TUint32 iStartPc;                 // the continuation in the copy
    TUint32 iHelperTid;
    };

static TStub *gStub;

static inline TUint32 Get32(const TUint8 *p)
    {
    return p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24);
    }

static inline void Put32(TUint8 *p, TUint32 v)
    {
    p[0] = (TUint8)v; p[1] = (TUint8)(v >> 8); p[2] = (TUint8)(v >> 16); p[3] = (TUint8)(v >> 24);
    }

// ---------------------------------------------------------------- messages to the agent

static void Send(TUint aType, TUint aSeq, const TUint8 *aData, TInt aLen)
    {
    TStub &s = *gStub;
    s.iSendLock.Wait();
    TNlDbgSlot &slot = s.iBox->iToAgent;
    for (TInt i = 0; slot.iBusy && i < 5000; i++)
        User::After(2000);            // the agent forwards the last message first
    if (aLen > KNlDbgMaxData)
        aLen = KNlDbgMaxData;
    slot.iType = aType;
    slot.iSeq = aSeq;
    slot.iLength = aLen;
    if (aLen)
        Mem::Copy(slot.iData, aData, aLen);
    slot.iBusy = 1;
    s.iToAgent.Signal();
    s.iSendLock.Signal();
    }

static void Reply(TUint aType, TUint aSeq, TInt aStatus, const TUint8 *aData = NULL, TInt aLen = 0)
    {
    TUint8 buf[4 + 17 * 4 + 32];
    TUint8 *out = buf;
    HBufC8 *big = NULL;
    if (aLen > (TInt)sizeof buf - 4)
        {
        big = HBufC8::New(aLen + 4);
        if (!big)
            {
            aStatus = KErrNoMemory;
            aLen = 0;
            }
        else
            out = (TUint8 *)big->Ptr();
        }
    Put32(out, (TUint32)aStatus);
    if (aStatus == KErrNone && aLen)
        Mem::Copy(out + 4, aData, aLen);
    else
        aLen = 0;
    Send(aType | 0x80, aSeq, out, 4 + aLen);
    delete big;
    }

static void SendStopped()
    {
    TStop &st = gStub->iStop;
    TUint8 ev[12];
    Put32(ev, st.iTid);
    Put32(ev + 4, st.iReason);
    Put32(ev + 8, st.iRegs[15]);
    Send(KNlDbgStopped, 0, ev, sizeof ev);
    }

// ---------------------------------------------------------------- stops

// Called in the faulting thread (see NglDbgHandlerAsm).
extern "C" void NglDbgHandlerC(TExcType aType, TUint32 *aEntrySp)
    {
    TStub *s = gStub;
    volatile TUint32 *f = (volatile TUint32 *)((TUint8 *)aEntrySp + KFrameOffset);
    if ((f[0] & 0x0FFFFFFFu) != 0x10)
        {
        // not the layout found on the N-Gage: look for the frame by its cpsr (user mode)
        f = NULL;
        for (TInt i = 12; i < 64 && !f; i++)
            if ((aEntrySp[i] & 0x0FFFFFFFu) == 0x10 && (aEntrySp[i + 4] & 1) == 0)
                f = aEntrySp + i;
        if (!f)
            User::Panic(_L("NGLDBG"), aType);
        }
    TUint32 pc = f[4];
    if (pc >= (TUint32)NglSafeCopy && pc < (TUint32)NglSafeCopyEnd)
        {
        f[4] = (TUint32)NglSafeCopyFault;   // the debugger named memory that is not there
        return;
        }
    if (!s || (TUint32)RThread().Id() == s->iHelperTid)
        User::Panic(_L("NGLDBG"), 1000 + aType);

    TStop &st = s->iStop;
    st.iTid = (TUint32)RThread().Id();
    st.iReason = aType;
    st.iFrame = f;
    st.iSuspended = EFalse;
    TInt i;
    for (i = 3; i <= 12; i++)
        st.iRegs[i] = f[i - 14];       // r3 at f[-11] .. r12 at f[-2]
    st.iRegs[14] = f[-1];
    st.iRegs[16] = f[0];
    st.iRegs[0] = f[1];
    st.iRegs[1] = f[2];
    st.iRegs[2] = f[3];
    st.iRegs[15] = f[4];
    st.iRegs[13] = (TUint32)(f + 5);
    st.iStopped = 1;
    SendStopped();
    s->iGo.Wait();                     // the helper signals on RESUME
    for (i = 3; i <= 12; i++)
        f[i - 14] = st.iRegs[i];
    f[-1] = st.iRegs[14];
    f[1] = st.iRegs[0];
    f[2] = st.iRegs[1];
    f[3] = st.iRegs[2];
    f[4] = st.iRegs[15];
    f[0] = (f[0] & 0x0FFFFFFFu) | (st.iRegs[16] & 0xF0000000u);   // condition flags only
    st.iFrame = NULL;
    }

// ---------------------------------------------------------------- the helper thread

static void Serve(TUint aType, TUint aSeq, const TUint8 *aIn, TInt aLen)
    {
    TStub &s = *gStub;
    TStop &st = s.iStop;
    switch (aType)
        {
    case KNlDbgInfo:
        {
        TUint8 out[32];
        Put32(out, s.iNewCode);
        Put32(out + 4, s.iCodeLink);
        Put32(out + 8, s.iCodeSize);
        Put32(out + 12, s.iDataRun);
        Put32(out + 16, s.iDataLink);
        Put32(out + 20, s.iDataSize);
        Put32(out + 24, RProcess().Id());
        Put32(out + 28, s.iMainTid);
        Reply(aType, aSeq, KErrNone, out, sizeof out);
        break;
        }
    case KNlDbgRead:
        {
        if (aLen < 8) { Reply(aType, aSeq, KErrArgument); break; }
        TUint32 addr = Get32(aIn), len = Get32(aIn + 4);
        if (len > (TUint32)KNlDbgMaxData - 8)
            len = KNlDbgMaxData - 8;
        HBufC8 *buf = HBufC8::New(len ? len : 1);
        if (!buf) { Reply(aType, aSeq, KErrNoMemory); break; }
        TInt r = NglSafeCopy((TAny *)buf->Ptr(), (const TAny *)addr, len);
        Reply(aType, aSeq, r ? KErrBadDescriptor : KErrNone, buf->Ptr(), len);
        delete buf;
        break;
        }
    case KNlDbgWrite:
        {
        if (aLen < 4) { Reply(aType, aSeq, KErrArgument); break; }
        TUint32 addr = Get32(aIn);
        TInt r = NglSafeCopy((TAny *)addr, aIn + 4, aLen - 4);
        if (r == 0 && addr + aLen - 4 > s.iNewCode && addr < s.iNewCode + s.iCodeSize)
            User::IMB_Range((TAny *)addr, (TAny *)(addr + aLen - 4));
        Reply(aType, aSeq, r ? KErrAccessDenied : KErrNone);
        break;
        }
    case KNlDbgRegs:
        if (!st.iStopped) { Reply(aType, aSeq, KErrNotReady); break; }
        {
        TUint8 out[17 * 4];
        for (TInt i = 0; i < 17; i++)
            Put32(out + 4 * i, st.iRegs[i]);
        Reply(aType, aSeq, KErrNone, out, sizeof out);
        }
        break;
    case KNlDbgSetRegs:
        if (!st.iStopped || aLen < 4 + 17 * 4) { Reply(aType, aSeq, KErrNotReady); break; }
        if (st.iSuspended) { Reply(aType, aSeq, KErrNotSupported); break; }   // no SetContext on EKA1
        for (TInt i = 0; i < 17; i++)
            if (i != 13)               // sp cannot move: the frame lives on the stack
                st.iRegs[i] = Get32(aIn + 4 + 4 * i);
        Reply(aType, aSeq, KErrNone);
        break;
    case KNlDbgResume:
        if (!st.iStopped) { Reply(aType, aSeq, KErrNone); break; }
        st.iStopped = 0;
        Reply(aType, aSeq, KErrNone);
        if (st.iSuspended)
            s.iMain.Resume();
        else
            s.iGo.Signal();
        break;
    case KNlDbgSuspend:
        if (st.iStopped) { Reply(aType, aSeq, KErrNone); SendStopped(); break; }
        {
        s.iMain.Suspend();
        TBuf8<256> ctx;
        s.iMain.Context(ctx);
        if (ctx.Length() < 68)
            {
            s.iMain.Resume();
            Reply(aType, aSeq, KErrNotSupported);
            break;
            }
        for (TInt i = 0; i < 17; i++)
            st.iRegs[i] = Get32(ctx.Ptr() + 4 * i);
        st.iTid = s.iMainTid;
        st.iReason = KNlDbgReasonInterrupt;
        st.iFrame = NULL;
        st.iSuspended = ETrue;
        st.iStopped = 1;
        Reply(aType, aSeq, KErrNone);
        SendStopped();
        }
        break;
    default:
        Reply(aType, aSeq, KErrNotSupported);
        break;
        }
    }

static TInt Helper(TAny *)
    {
    TStub &s = *gStub;
    // the helper's own faults (bad addresses from the debugger) go to NglSafeCopyFault
    RThread().SetExceptionHandler(NglDbgHandlerAsm, KExceptionsDebugged);
    if (s.iMain.Open(s.iMainTid) != KErrNone)
        return KErrNotFound;
    for (;;)
        {
        s.iToStub.Wait();
        TNlDbgSlot &in = s.iBox->iToStub;
        if (!in.iBusy)
            continue;
        TUint type = in.iType, seq = in.iSeq;
        TInt len = in.iLength;
        HBufC8 *copy = HBufC8::New(len ? len : 1);
        if (copy)
            Mem::Copy((TAny *)copy->Ptr(), in.iData, len);
        in.iBusy = 0;
        if (copy)
            Serve(type, seq, copy->Ptr(), len);
        else
            Reply(type, seq, KErrNoMemory);
        delete copy;
        }
    }

// ---------------------------------------------------------------- start-up

// Reads one relocation section of the image file and applies it to the words
// at aBase that point into the old code.
static TInt Relocate(RFile &aFile, TUint32 aSectionOffset, TUint8 *aBase, TUint32 aSize, TUint32 aOld,
                     TUint32 aOldEnd, TInt32 aDelta)
    {
    if (!aSectionOffset)
        return KErrNone;
    TBuf8<8> h;
    TInt r = aFile.Read(aSectionOffset, h, 8);
    if (r != KErrNone || h.Length() < 8)
        return r ? r : KErrCorrupt;
    TInt size = (TInt)Get32(h.Ptr());
    HBufC8 *buf = HBufC8::New(size ? size : 1);
    if (!buf)
        return KErrNoMemory;
    TPtr8 p = buf->Des();
    r = aFile.Read(aSectionOffset + 8, p, size);
    if (r == KErrNone && p.Length() < size)
        r = KErrCorrupt;
    const TUint8 *q = p.Ptr(), *end = q + size;
    while (r == KErrNone && q + 8 <= end)
        {
        TUint32 page = Get32(q), bsize = Get32(q + 4);
        if (bsize < 8 || q + bsize > end) { r = KErrCorrupt; break; }
        for (const TUint8 *e = q + 8; e + 2 <= q + bsize; e += 2)
            {
            TUint entry = e[0] | (e[1] << 8);
            if (!entry)
                continue;
            TUint32 off = page + (entry & 0xFFF);
            if (off + 4 > aSize)
                continue;
            TUint8 *w = aBase + off;
            TUint32 v = Get32(w);
            if (v >= aOld && v < aOldEnd)
                Put32(w, v + aDelta);
            }
        q += bsize;
        }
    delete buf;
    return r;
    }

static TInt Setup(TStub &s)
    {
    // the image file: header and relocation sections
    TFileName name = RProcess().FileName();
    RFs fs;
    TInt r = fs.Connect();
    if (r != KErrNone)
        return r;
    RFile file;
    r = file.Open(fs, name, EFileRead | EFileShareReadersOnly);
    if (r != KErrNone)
        {
        fs.Close();
        return r;
        }
    TBuf8<KHdrSize> hdr;
    r = file.Read(0, hdr, KHdrSize);
    if (r == KErrNone && hdr.Length() < KHdrSize)
        r = KErrCorrupt;
    if (r == KErrNone)
        {
        const TUint8 *h = hdr.Ptr();
        s.iCodeSize = Get32(h + KHdrCodeSize);
        s.iCodeLink = Get32(h + KHdrCodeBase);
        s.iDataLink = Get32(h + KHdrDataBase);
        s.iDataSize = Get32(h + KHdrDataSize) + Get32(h + KHdrBssSize);
        s.iOldCode = (TUint32)_E32Startup - Get32(h + KHdrEntry);
        // the copy
        r = s.iCode.CreateLocalCode(s.iCodeSize, s.iCodeSize);
        if (r == KErrNone)
            {
            s.iNewCode = (TUint32)s.iCode.Base();
            Mem::Copy((TAny *)s.iNewCode, (const TAny *)s.iOldCode, s.iCodeSize);
            TInt32 delta = (TInt32)(s.iNewCode - s.iOldCode);
            r = Relocate(file, Get32(h + KHdrCodeRelocs), (TUint8 *)s.iNewCode, s.iCodeSize, s.iOldCode,
                         s.iOldCode + s.iCodeSize, delta);
            if (r == KErrNone && Get32(h + KHdrDataSize) && s.iDataRun)
                r = Relocate(file, Get32(h + KHdrDataRelocs), (TUint8 *)s.iDataRun, Get32(h + KHdrDataSize),
                             s.iOldCode, s.iOldCode + s.iCodeSize, delta);
            User::IMB_Range((TAny *)s.iNewCode, (TAny *)(s.iNewCode + s.iCodeSize));
            }
        }
    file.Close();
    fs.Close();
    return r;
    }

extern "C" char __ngage_data_start[] __attribute__((weak));
extern "C" void NglEmulatorStart(const TUint32 *aInfo);

asm(
"\t.text\n"
"\t.align 2\n"
"\t.global NglEmulatorStart\n"
"NglEmulatorStart:\n"
"\tmov r8, r8\n"
"\tmov r9, r9\n"
"\tmov r10, r10\n"
"\tmov r11, r11\n"
"\tbx lr\n"
);

static void NotifyEmulator()
    {
    RFs fs;
    if (fs.Connect() != KErrNone)
        return;
    RFile request;
    TInt r = request.Open(fs, _L("E:\\ngage-emu\\launch.txt"), EFileRead | EFileShareReadersOnly);
    if (r == KErrNone)
        {
        TBuf8<KMaxFileName> bytes;
        r = request.Read(bytes);
        request.Close();
        while (bytes.Length() && (bytes[bytes.Length()-1] == '\r' || bytes[bytes.Length()-1] == '\n'))
            bytes.SetLength(bytes.Length()-1);
        TFileName path;
        path.Copy(bytes);
        if (r == KErrNone && path.CompareF(RProcess().FileName()) == 0)
            {
            RFile image;
            r = image.Open(fs, path, EFileRead | EFileShareReadersOnly);
            if (r == KErrNone)
                {
                TBuf8<KHdrSize> hdr;
                r = image.Read(0, hdr, KHdrSize);
                image.Close();
                if (r == KErrNone && hdr.Length() == KHdrSize)
                    {
                    const TUint8 *h = hdr.Ptr();
                    TUint32 info[5];
                    info[0] = 0x4e474442;
                    info[1] = (TUint32)_E32Startup - Get32(h + KHdrEntry);
                    info[2] = Get32(h + KHdrCodeBase);
                    info[3] = (TUint32)__ngage_data_start;
                    info[4] = Get32(h + KHdrDataBase);
                    NglEmulatorStart(info);
                    }
                else
                    RDebug::Print(_L("ngage-emu: cannot read debug image header (%d)"), r);
                }
            else
                RDebug::Print(_L("ngage-emu: cannot open debug image (%d)"), r);
            }
        }
    fs.Close();
    }

extern "C" void *__ngage_debugstub_start(void *aContinue)
    {
    NotifyEmulator();
    RChunk box;
    if (box.OpenGlobal(KNlDbgChunk, EFalse) != KErrNone)
        return NULL;                              // no agent: run normally
    TNlDbgBox *b = (TNlDbgBox *)box.Base();
    if (b->iMagic != KNlDbgMagic || b->iVersion != KNlDbgVersion || b->iState != KNlDbgWanted ||
        b->iTargetPid != (TUint32)RProcess().Id())
        {
        box.Close();
        return NULL;                              // somebody else is being debugged
        }
    TStub *s = new TStub;
    if (!s)
        {
        box.Close();
        return NULL;
        }
    Mem::FillZ(s, sizeof *s);
    gStub = s;
    s->iBoxChunk = box;
    s->iBox = b;
    s->iDataRun = (TUint32)__ngage_data_start;
    s->iMainTid = (TUint32)RThread().Id();
    TInt r = s->iToStub.OpenGlobal(KNlDbgToStub);
    if (r == KErrNone)
        r = s->iToAgent.OpenGlobal(KNlDbgToAgent);
    if (r == KErrNone)
        r = s->iGo.CreateLocal(0);
    if (r == KErrNone)
        r = s->iSendLock.CreateLocal();
    if (r == KErrNone)
        r = Setup(*s);
    if (r != KErrNone)
        {
        b->iState = KNlDbgIdle;                   // the host reports that the stub could not start
        gStub = NULL;
        return NULL;
        }
    s->iStartPc = (TUint32)aContinue + (s->iNewCode - s->iOldCode);

    RThread helper;
    r = helper.Create(_L("NGLinkDbg"), Helper, 0x2000, NULL, NULL);
    if (r != KErrNone)
        {
        b->iState = KNlDbgIdle;
        gStub = NULL;
        return NULL;
        }
    s->iHelperTid = (TUint32)helper.Id();
    helper.SetPriority(EPriorityMore);
    helper.Resume();
    helper.Close();
    RThread().SetExceptionHandler(NglDbgHandlerAsm, KExceptionsDebugged);
    b->iState = KNlDbgAttached;

    // stopped at start: the debugger sets its breakpoints, then resumes
    TStop &st = s->iStop;
    st.iTid = s->iMainTid;
    st.iReason = KNlDbgReasonStart;
    st.iFrame = NULL;
    st.iSuspended = EFalse;
    Mem::FillZ(st.iRegs, sizeof st.iRegs);
    st.iRegs[15] = s->iStartPc;
    TUint32 here = 0;
    st.iRegs[13] = (TUint32)&here;             // this stack, for the debugger's frame unwinder
    st.iRegs[16] = 0x10;
    st.iStopped = 1;
    SendStopped();
    s->iGo.Wait();
    return (void *)st.iRegs[15];               // the debugger may have moved the start (jump)
    }
