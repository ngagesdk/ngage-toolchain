/*
 * Debugging between the ngage-link agent and the debug stub inside a Debug
 * build (device/ngagelink/stub).  They share one global chunk, the mailbox,
 * and two global semaphores:
 *
 *   agent -> stub:  fill iToStub, set its iBusy, signal KNlDbgToStub
 *   stub -> agent:  fill iToAgent, set its iBusy, signal KNlDbgToAgent
 *
 * The reader clears iBusy when it has taken the message; a writer waits for
 * that first.  The messages are the debug channel frames of the wire
 * protocol (type, seq, payload), passed through unchanged by the agent.
 */
#ifndef NGAGEDBG_H
#define NGAGEDBG_H

#include <e32std.h>

_LIT(KNlDbgChunk, "NGLinkDbg");
_LIT(KNlDbgToStub, "NGLinkDbgToStub");
_LIT(KNlDbgToAgent, "NGLinkDbgToAgent");

const TUint32 KNlDbgMagic = 0x4742444E;       // "NDBG"
const TUint32 KNlDbgVersion = 1;
const TInt KNlDbgMaxData = 0x8000;            // payload bytes per message

// iState
const TUint32 KNlDbgIdle = 0;                 // no program to debug
const TUint32 KNlDbgWanted = 1;               // iTargetPid should attach at start-up
const TUint32 KNlDbgAttached = 2;             // the stub of iTargetPid is serving

// debug channel (3) message types
const TUint KNlChanDebug = 3;
const TUint KNlDbgInfo = 0x01;                // -> code new/link/size, data run/link/size, pid, main tid
const TUint KNlDbgRead = 0x02;                // addr, len -> bytes
const TUint KNlDbgWrite = 0x03;               // addr, bytes
const TUint KNlDbgRegs = 0x04;                // tid -> r0..r15, cpsr
const TUint KNlDbgSetRegs = 0x05;             // tid, r0..r15, cpsr
const TUint KNlDbgResume = 0x06;
const TUint KNlDbgSuspend = 0x07;             // stop the program (Ctrl-C)
const TUint KNlDbgStopped = 0x81;             // event: tid, reason, pc

// KNlDbgStopped reasons besides TExcType values
const TUint KNlDbgReasonStart = 100;          // stopped before the program's own code runs
const TUint KNlDbgReasonInterrupt = 101;      // stopped by KNlDbgSuspend

struct TNlDbgSlot
    {
    volatile TUint32 iBusy;
    TUint32 iType;
    TUint32 iSeq;
    TUint32 iLength;
    TUint8 iData[KNlDbgMaxData];
    };

struct TNlDbgBox
    {
    TUint32 iMagic;
    TUint32 iVersion;
    volatile TUint32 iState;
    volatile TUint32 iTargetPid;
    TNlDbgSlot iToStub;
    TNlDbgSlot iToAgent;
    };

const TInt KNlDbgChunkSize = (sizeof(TNlDbgBox) + 0xFFF) & ~0xFFF;

#endif
