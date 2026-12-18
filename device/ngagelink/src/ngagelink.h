/*
 * ngage-link wire protocol constants, shared by the agent sources.
 * tools/ngage-link/ngage-link.c has the same values for the host side;
 * tools/ngage-link/PROTOCOL.md describes every message.
 */
#ifndef NGAGELINK_H
#define NGAGELINK_H

#include <e32std.h>

// UIDs (test range, no Symbian allocation needed on 6.1)
const TUint32 KNlUidAgent = 0x0E4E4C00;       // ngagelinksrv.exe
const TUint32 KNlUidRecognizer = 0x0E4E4C01;  // ngagelink.mdl (boot starter)

// ngage-link service UUID 7d4e47a1-5c2b-4c1e-9a6f-0e4e4c000001
const TUint32 KNlUuid0 = 0x7D4E47A1;
const TUint32 KNlUuid1 = 0x5C2B4C1E;
const TUint32 KNlUuid2 = 0x9A6F0E4E;
const TUint32 KNlUuid3 = 0x4C000001;
const TUint32 KNlSerialPortClass = 0x1101;
const TUint32 KNlL2capUuid = 0x0100;
const TUint32 KNlRfcommUuid = 0x0003;

const TUint KNlProtocolVersion = 1;
const TUint KNlAgentVersion = 3;

// frame: 'N' 'L' channel type seq(16) length(32), little endian
const TInt KNlHeaderSize = 10;
const TUint KNlSync0 = 0x4E;
const TUint KNlSync1 = 0x4C;
const TUint KNlReply = 0x80;               // type bit: reply or event

const TUint KNlChanControl = 0;
const TUint KNlChanFiles = 1;
const TUint KNlChanProcess = 2;

// control
const TUint KNlHello = 0x01;
const TUint KNlPing = 0x02;
const TUint KNlShutdown = 0x03;
// files
const TUint KNlStat = 0x01;
const TUint KNlPutBegin = 0x02;
const TUint KNlPutData = 0x03;
const TUint KNlPutEnd = 0x04;
const TUint KNlDelete = 0x05;
const TUint KNlMkDir = 0x06;
const TUint KNlList = 0x07;
const TUint KNlGet = 0x08;
// process
const TUint KNlStart = 0x01;
const TUint KNlKill = 0x02;
const TUint KNlInstall = 0x03;
const TUint KNlStartDebug = 0x04;          // like KNlStart, the program's debug stub attaches
const TUint KNlExited = 0x81;              // event

#endif
