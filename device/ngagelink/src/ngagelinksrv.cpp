/*
 * ngagelinksrv.exe: the ngage-link agent on the N-Gage.
 *
 * A headless server that listens on Bluetooth RFCOMM and lets a paired PC
 * copy files to the phone, start .exe and .app programs, report how they
 * exit and open .sis files in the installer.  The host side is
 * tools/ngage-link in the toolchain repository; the wire protocol is
 * described in tools/ngage-link/PROTOCOL.md.
 *
 * Design notes:
 *  - One thread, no active scheduler: blocking calls plus
 *    User::WaitForAnyRequest() for the two things that complete on their
 *    own (the next frame from the PC, and the exit of the started program).
 *  - The RFCOMM channel is picked by the stack and published in an SDP
 *    record (Serial Port class plus the ngage-link service UUID), so the PC
 *    never needs a fixed channel.
 *  - Only paired computers can connect: the channel requires
 *    authentication and encryption, but no per-connection prompt.
 *  - Writes to C: keep a reserve free, because a full C: drive can make
 *    the N-Gage hang on a white screen.
 *  - Compiled with the GCC2 backend: SDP record building calls virtual
 *    functions of SDK classes, which need the original C++ ABI.
 */
#include <e32base.h>
#include <e32std.h>
#include <f32file.h>
#include <es_sock.h>
#include <bt_sock.h>
#include <btsdp.h>
#include <btmanclient.h>
#include <apgcli.h>
#include <apacmdln.h>

#include "ngagelink.h"
#include "ngagedbg.h"

_LIT(KMutexName, "NGageLinkAgent");
_LIT(KRfcommName, "RFCOMM");
_LIT(KServiceName, "ngage-link");
_LIT(KServiceDescription, "N-Gage SDK deploy and debug agent");
_LIT(KTempSuffix, ".nlk");

const TInt KMaxPayload = 0x10000;             // 64 KB, as in the protocol
const TInt KReserveC = 512 * 1024;            // bytes kept free on C:
const TInt KReserveOther = 16 * 1024;         // bytes kept free elsewhere
const TInt KRetryDelay = 15 * 1000000;        // 15 s between start-up attempts

// ---------------------------------------------------------------- helpers

static void Put8(TDes8& aBuf, TUint aValue)
    {
    aBuf.Append((TUint8)aValue);
    }

static void Put16(TDes8& aBuf, TUint aValue)
    {
    aBuf.Append((TUint8)(aValue & 0xFF));
    aBuf.Append((TUint8)((aValue >> 8) & 0xFF));
    }

static void Put32(TDes8& aBuf, TUint aValue)
    {
    Put16(aBuf, aValue & 0xFFFF);
    Put16(aBuf, (aValue >> 16) & 0xFFFF);
    }

static void PutStr(TDes8& aBuf, const TDesC& aStr)
    {
    TInt n = aStr.Length();
    if (n > 255)
        n = 255;
    Put16(aBuf, n);
    for (TInt i = 0; i < n; i++)
        Put16(aBuf, aStr[i]);
    }

// Reads little-endian fields from a received payload.
class TReader
    {
public:
    TReader(const TDesC8& aData) : iData(aData), iPos(0), iError(KErrNone) {}
    TUint U8()
        {
        if (iPos + 1 > iData.Length()) { iError = KErrCorrupt; return 0; }
        return iData[iPos++];
        }
    TUint U16()
        {
        TUint lo = U8();
        TUint hi = U8();
        return lo | (hi << 8);
        }
    TUint U32()
        {
        TUint lo = U16();
        TUint hi = U16();
        return lo | (hi << 16);
        }
    void Str(TDes& aOut)
        {
        aOut.Zero();
        TUint n = U16();
        if ((TInt)n > aOut.MaxLength()) { iError = KErrBadName; return; }
        for (TUint i = 0; i < n && iError == KErrNone; i++)
            aOut.Append((TChar)U16());
        }
    TPtrC8 Rest() const
        {
        return iData.Mid(iPos);
        }
    TInt Error() const { return iError; }
private:
    const TDesC8& iData;
    TInt iPos;
    TInt iError;
    };

// ---------------------------------------------------------------- the agent

class CAgent : public CBase
    {
public:
    CAgent();
    ~CAgent();
    void ConstructL();
    void RunL();              // returns only on SHUTDOWN

private:
    // start-up
    void StartListeningL();
    void StopListening();
    void SetSecurityL(TInt aChannel);
    void AdvertiseL(TInt aChannel);
    // one connected PC
    void ServeL();
    void IssueRead();
    void HandleFrameL();
    void SendFrameL(TUint aChannel, TUint aType, TUint aSeq, const TDesC8& aPayload);
    void ReplyL(TInt aStatus);   // reply with the status and iOut as data
    // requests
    void HelloL();
    void StatL(TReader& aIn);
    void PutBeginL(TReader& aIn);
    void PutDataL(TReader& aIn);
    void PutEndL();
    void DeleteL(TReader& aIn);
    void MkDirL(TReader& aIn);
    void ListL(TReader& aIn);
    void GetL(TReader& aIn);
    void StartL(TReader& aIn, TBool aDebug = EFalse);
    void InstallL(TReader& aIn);
    // debugging: relay between the PC and the debug stub in the program
    void EnsureDebugL();
    void DebugRequestL();
    void DebugEventL();
    void DebugReset();
    TBool DebugPending() const { return iDbgReady && iDbgStatus != KRequestPending; }
    // programs
    void KillProgram();
    void ProgramExitedL();
    // files
    TInt CheckSpace(const TDesC& aPath, TInt aBytes);
    TUint32 FileCrc(RFile& aFile, TInt& aSize);
    void AbortPut();
    TUint32 Crc(TUint32 aCrc, const TDesC8& aData);
    void Notify(const TDesC& aText);
    void Log(const TDesC& aText, TInt aCode = 0);

private:
    RFs iFs;
    RSocketServ iSockServ;
    RSocket iListener;
    RSocket iConn;
    TBool iListening;
    TBool iConnected;
    TBool iShutdown;
    TBool iServing;                   // a PC is connected and ServeL() runs
    RSdp iSdp;
    RSdpDatabase iSdpDb;
    TSdpServRecordHandle iRecord;
    TInt iChannel;

    // frame reception
    TBuf8<KNlHeaderSize> iHeader;
    HBufC8* iPayloadBuf;
    TPtr8 iPayload;
    TBool iReadingHeader;
    TRequestStatus iReadStatus;
    TUint iChan;
    TUint iType;
    TUint iSeq;
    HBufC8* iOutBuf;          // reply data, filled by the request handlers
    TPtr8 iOut;
    HBufC8* iSendBuf;

    // file being received
    RFile iPutFile;
    TBool iPutOpen;
    TFileName iPutPath;
    TFileName iPutTemp;
    TUint32 iPutCrc;
    TUint32 iPutExpectedCrc;
    TInt iPutSize;
    TInt iPutReceived;

    // program started by the PC
    RProcess iProcess;
    TBool iProcessOpen;
    TRequestStatus iLogonStatus;
    TUint iProgramId;

    TUint32 iCrcTable[256];

    // debugging (see ngagedbg.h)
    TBool iDbgReady;
    RChunk iDbgChunk;
    TNlDbgBox* iBox;
    RSemaphore iDbgToStub;
    RSemaphore iDbgToAgent;
    RSemaphore iDbgArmed;             // the waiter thread may complete iDbgStatus again
    TRequestStatus iDbgStatus;        // completed by the waiter thread when the stub sent something

    // E:\ngage-link\agent.log: start-up steps and errors, for troubleshooting
    RFile iLogFile;
    TBool iLogOpen;
    TPtrC iStage;                     // start-up step in progress
    };

// Waits on the stub's semaphore and wakes the agent's main thread, which
// only waits with User::WaitForAnyRequest().
struct TDbgWaiter
    {
    TThreadId iMain;
    TRequestStatus* iStatus;
    RSemaphore* iToAgent;
    RSemaphore* iArmed;
    };

static TInt DbgWaiter(TAny* aPtr)
    {
    TDbgWaiter w = *(TDbgWaiter*)aPtr;
    delete (TDbgWaiter*)aPtr;
    RThread main;
    if (main.Open(w.iMain) != KErrNone)
        return KErrNotFound;
    for (;;)
        {
        w.iToAgent->Wait();
        TRequestStatus* st = w.iStatus;
        main.RequestComplete(st, KErrNone);
        w.iArmed->Wait();             // until the main thread took the message
        }
    }

CAgent::CAgent()
    : iPayload(0, 0), iOut(0, 0), iStage(KNullDesC)
    {
    }

CAgent::~CAgent()
    {
    AbortPut();
    StopListening();
    if (iProcessOpen)
        {
        iProcess.LogonCancel(iLogonStatus);
        User::WaitForRequest(iLogonStatus);
        iProcess.Close();
        }
    iSockServ.Close();
    iFs.Close();
    delete iPayloadBuf;
    delete iOutBuf;
    delete iSendBuf;
    if (iLogOpen)
        iLogFile.Close();
    }

void CAgent::ConstructL()
    {
    User::LeaveIfError(iFs.Connect());
    // the log goes to the memory card only (never fill C:); no card, no log
    _LIT(KLogDir, "E:\\ngage-link\\");
    _LIT(KLogFile, "E:\\ngage-link\\agent.log");
    iFs.MkDirAll(KLogDir);
    if (iLogFile.Replace(iFs, KLogFile, EFileWrite | EFileShareAny) == KErrNone)
        iLogOpen = ETrue;
    TBuf<64> version;
    version.Format(_L("agent version %d, protocol %d"), KNlAgentVersion, KNlProtocolVersion);
    Log(version);
    iPayloadBuf = HBufC8::NewL(KMaxPayload);
    iPayload.Set((TUint8*)iPayloadBuf->Ptr(), 0, 0);
    iOutBuf = HBufC8::NewL(KMaxPayload - 4);
    iOut.Set(iOutBuf->Des());
    iSendBuf = HBufC8::NewL(KMaxPayload + KNlHeaderSize);
    for (TUint32 n = 0; n < 256; n++)
        {
        TUint32 c = n;
        for (TInt k = 0; k < 8; k++)
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        iCrcTable[n] = c;
        }
    }

TUint32 CAgent::Crc(TUint32 aCrc, const TDesC8& aData)
    {
    TUint32 c = aCrc ^ 0xFFFFFFFFu;
    const TUint8* p = aData.Ptr();
    for (TInt i = 0; i < aData.Length(); i++)
        c = iCrcTable[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
    }

void CAgent::Notify(const TDesC& aText)
    {
    User::InfoPrint(aText);
    Log(aText);
    }

void CAgent::Log(const TDesC& aText, TInt aCode)
    {
    if (!iLogOpen)
        return;
    TBuf8<160> line;
    TTime now;
    now.HomeTime();
    TDateTime t = now.DateTime();
    line.Format(_L8("%02d:%02d:%02d "), t.Hour(), t.Minute(), t.Second());
    for (TInt i = 0; i < aText.Length() && line.Length() < 140; i++)
        line.Append((TUint8)(aText[i] < 0x80 ? aText[i] : '?'));
    if (aCode != 0)
        line.AppendFormat(_L8(" (error %d)"), aCode);
    line.Append(_L8("\r\n"));
    iLogFile.Write(line);
    iLogFile.Flush();
    }

// ---------------------------------------------------------------- listening

void CAgent::StartListeningL()
    {
    iStage.Set(_L("socket server"));
    User::LeaveIfError(iSockServ.Connect());
    iStage.Set(_L("RFCOMM socket"));
    User::LeaveIfError(iListener.Open(iSockServ, KRfcommName));
    iListening = ETrue;
    TInt channel = 0;
    iStage.Set(_L("free RFCOMM channel"));
    User::LeaveIfError(iListener.GetOpt(KRFCOMMGetAvailableServerChannel, KSolBtRFCOMM, channel));
    TBTSockAddr addr;
    addr.SetPort(channel);
    iStage.Set(_L("bind"));
    User::LeaveIfError(iListener.Bind(addr));
    iStage.Set(_L("listen"));
    User::LeaveIfError(iListener.Listen(1));
    iChannel = channel;
    iStage.Set(_L("security settings"));
    SetSecurityL(channel);
    iStage.Set(_L("SDP record"));
    AdvertiseL(channel);
    TBuf<48> msg;
    msg.Format(_L("listening on RFCOMM channel %d"), channel);
    Log(msg);
    }

void CAgent::StopListening()
    {
    if (iConnected)
        {
        iConn.Close();
        iConnected = EFalse;
        }
    if (iRecord)
        {
        TRAPD(ignore, iSdpDb.DeleteRecordL(iRecord));
        iRecord = 0;
        }
    iSdpDb.Close();
    iSdp.Close();
    if (iListening)
        {
        iListener.Close();
        iListening = EFalse;
        }
    iSockServ.Close();
    }

void CAgent::SetSecurityL(TInt aChannel)
    {
    RBTMan man;
    User::LeaveIfError(man.Connect());
    CleanupClosePushL(man);
    RBTSecuritySettings settings;
    User::LeaveIfError(settings.Open(man));
    CleanupClosePushL(settings);
    TBTServiceSecurity security(TUid::Uid(KNlUidAgent), KSolBtRFCOMM, aChannel);
    security.SetAuthentication(ETrue);     // paired computers only
    security.SetEncryption(ETrue);
    security.SetAuthorisation(EFalse);     // no prompt on every connection
    TRequestStatus status;
    settings.RegisterService(security, status);
    User::WaitForRequest(status);
    User::LeaveIfError(status.Int());
    CleanupStack::PopAndDestroy(2);        // settings, man
    }

void CAgent::AdvertiseL(TInt aChannel)
    {
    User::LeaveIfError(iSdp.Connect());
    User::LeaveIfError(iSdpDb.Open(iSdp));

    // service classes: ngage-link UUID first, Serial Port second
    CSdpAttrValueDES* classes = CSdpAttrValueDES::NewDESL(NULL);
    CleanupStack::PushL(classes);
    classes->StartListL()
        ->BuildUUIDL(TUUID(KNlUuid0, KNlUuid1, KNlUuid2, KNlUuid3))
        ->BuildUUIDL(TUUID(KNlSerialPortClass))
        ->EndListL();
    iSdpDb.CreateServiceRecordL(*classes, iRecord);
    CleanupStack::PopAndDestroy(classes);

    TBuf8<1> channel;
    channel.Append((TUint8)aChannel);
    CSdpAttrValueDES* protocols = CSdpAttrValueDES::NewDESL(NULL);
    CleanupStack::PushL(protocols);
    protocols->StartListL()
        ->BuildDESL()->StartListL()
            ->BuildUUIDL(TUUID(KNlL2capUuid))
        ->EndListL()
        ->BuildDESL()->StartListL()
            ->BuildUUIDL(TUUID(KNlRfcommUuid))
            ->BuildUintL(channel)
        ->EndListL()
    ->EndListL();
    iSdpDb.UpdateAttributeL(iRecord, KSdpAttrIdProtocolDescriptorList, *protocols);
    CleanupStack::PopAndDestroy(protocols);

    iSdpDb.UpdateAttributeL(iRecord, KSdpAttrIdBasePrimaryLanguage + KSdpAttrIdOffsetServiceName,
                            KServiceName);
    iSdpDb.UpdateAttributeL(iRecord, KSdpAttrIdBasePrimaryLanguage + KSdpAttrIdOffsetServiceDescription,
                            KServiceDescription);
    iSdpDb.UpdateAttributeL(iRecord, KSdpAttrIdServiceAvailability, 0xFF);
    }

// ---------------------------------------------------------------- main loop

void CAgent::RunL()
    {
    TBool announced = EFalse;
    while (!iShutdown)
        {
        // Bluetooth may be off: keep trying, so switching it on later is enough.
        TRAPD(err, StartListeningL());
        if (err != KErrNone)
            {
            TBuf<64> msg(_L("start failed at "));
            msg.Append(iStage);
            Log(msg, err);
            StopListening();
            User::After(KRetryDelay);
            continue;
            }
        if (!announced)
            {
            Notify(_L("ngage-link ready"));
            announced = ETrue;
            }
        while (!iShutdown)
            {
            User::LeaveIfError(iConn.Open(iSockServ));
            iConnected = ETrue;
            TRequestStatus status;
            iListener.Accept(iConn, status);
            // also watch a program that is still running from the last connection
            for (;;)
                {
                User::WaitForAnyRequest();
                if (DebugPending())
                    DebugEventL();        // nobody to forward it to: just take it
                if (status != KRequestPending)
                    break;
                if (iProcessOpen && iLogonStatus != KRequestPending)
                    ProgramExitedL();     // nobody to report to: just clean up
                }
            if (status.Int() != KErrNone)
                {
                Log(_L("accept failed, restarting"), status.Int());
                iConn.Close();
                iConnected = EFalse;
                break;                    // listener broken (Bluetooth switched off?): start again
                }
            Notify(_L("ngage-link: PC connected"));
            iServing = ETrue;
            TRAPD(serveErr, ServeL());
            iServing = EFalse;
            if (serveErr != KErrNone)
                Log(_L("connection ended"), serveErr);
            AbortPut();
            iConn.Close();
            iConnected = EFalse;
            if (!iShutdown)
                Notify(_L("ngage-link: PC disconnected"));
            }
        StopListening();
        }
    }

void CAgent::IssueRead()
    {
    if (iReadingHeader)
        {
        iHeader.SetLength(KNlHeaderSize);
        iConn.Read(iHeader, iReadStatus);
        }
    else
        {
        iConn.Read(iPayload, iReadStatus);   // iPayload's maximum length is the frame's payload length
        }
    }

void CAgent::ServeL()
    {
    iReadingHeader = ETrue;
    IssueRead();
    for (;;)
        {
        User::WaitForAnyRequest();
        if (iReadStatus != KRequestPending)
            {
            if (iReadStatus.Int() != KErrNone)
                return;           // disconnected
            if (iReadingHeader)
                {
                if (iHeader[0] != KNlSync0 || iHeader[1] != KNlSync1)
                    return;       // out of sync: drop the connection, the PC reconnects
                iChan = iHeader[2];
                iType = iHeader[3];
                iSeq = iHeader[4] | (iHeader[5] << 8);
                TUint len = iHeader[6] | (iHeader[7] << 8) | (iHeader[8] << 16) | (iHeader[9] << 24);
                if (len > (TUint)KMaxPayload)
                    return;
                // RSocket::Read() completes when the descriptor is full up to its
                // maximum length, so the payload descriptor gets exactly len bytes
                iPayload.Set((TUint8*)iPayloadBuf->Ptr(), 0, len);
                if (len == 0)
                    HandleFrameL();
                else
                    iReadingHeader = EFalse;
                }
            else
                {
                HandleFrameL();
                iReadingHeader = ETrue;
                }
            if (iShutdown)
                return;
            IssueRead();
            }
        else if (DebugPending())
            {
            DebugEventL();
            }
        else if (iProcessOpen && iLogonStatus != KRequestPending)
            {
            ProgramExitedL();
            }
        }
    }

void CAgent::SendFrameL(TUint aChannel, TUint aType, TUint aSeq, const TDesC8& aPayload)
    {
    TPtr8 buf = iSendBuf->Des();
    buf.Zero();
    Put8(buf, KNlSync0);
    Put8(buf, KNlSync1);
    Put8(buf, aChannel);
    Put8(buf, aType);
    Put16(buf, aSeq);
    Put32(buf, aPayload.Length());
    buf.Append(aPayload);
    TRequestStatus status;
    iConn.Write(buf, status);
    User::WaitForRequest(status);
    User::LeaveIfError(status.Int());
    }

void CAgent::ReplyL(TInt aStatus)
    {
    TPtr8 buf = iPayloadBuf->Des();   // the request payload is no longer needed
    buf.Zero();
    Put32(buf, (TUint)aStatus);
    if (aStatus == KErrNone)
        buf.Append(iOut);
    SendFrameL(iChan, iType | KNlReply, iSeq, buf);
    }

void CAgent::HandleFrameL()
    {
    TReader in(iPayload);
    iOut.Zero();
    switch ((iChan << 8) | iType)
        {
    case (KNlChanControl << 8) | KNlHello:   HelloL(); break;
    case (KNlChanControl << 8) | KNlPing:    ReplyL(KErrNone); break;
    case (KNlChanControl << 8) | KNlShutdown:
        ReplyL(KErrNone);
        iShutdown = ETrue;
        break;
    case (KNlChanFiles << 8) | KNlStat:      StatL(in); break;
    case (KNlChanFiles << 8) | KNlPutBegin:  PutBeginL(in); break;
    case (KNlChanFiles << 8) | KNlPutData:   PutDataL(in); break;
    case (KNlChanFiles << 8) | KNlPutEnd:    PutEndL(); break;
    case (KNlChanFiles << 8) | KNlDelete:    DeleteL(in); break;
    case (KNlChanFiles << 8) | KNlMkDir:     MkDirL(in); break;
    case (KNlChanFiles << 8) | KNlList:      ListL(in); break;
    case (KNlChanFiles << 8) | KNlGet:       GetL(in); break;
    case (KNlChanProcess << 8) | KNlStart:   StartL(in); break;
    case (KNlChanProcess << 8) | KNlKill:
        KillProgram();
        ReplyL(KErrNone);
        break;
    case (KNlChanProcess << 8) | KNlInstall: InstallL(in); break;
    case (KNlChanProcess << 8) | KNlStartDebug: StartL(in, ETrue); break;
    default:
        if (iChan == KNlChanDebug)
            {
            DebugRequestL();
            break;
            }
        ReplyL(KErrNotSupported);
        break;
        }
    }

// ---------------------------------------------------------------- control

void CAgent::HelloL()
    {
    Put16(iOut, KNlProtocolVersion);
    Put16(iOut, KNlAgentVersion);
    // drives with media: letter, free and size in KB
    TDriveList drives;
    iFs.DriveList(drives);
    TInt count = 0;
    TBuf8<8 * 9> list;                   // up to 8 drives of 9 bytes
    for (TInt d = 0; d < KMaxDrives && count < 8; d++)
        {
        if (!drives[d])
            continue;
        TVolumeInfo vol;
        if (iFs.Volume(vol, d) != KErrNone)
            continue;
        TChar letter;
        iFs.DriveToChar(d, letter);
        if (letter == 'Z')
            continue;                    // ROM
        Put8(list, (TUint)letter);
        Put32(list, (vol.iFree.High() << 22) | (vol.iFree.Low() >> 10));
        Put32(list, (vol.iSize.High() << 22) | (vol.iSize.Low() >> 10));
        count++;
        }
    Put8(iOut, count);
    iOut.Append(list);
    TFileName self = RProcess().FileName();
    PutStr(iOut, self);
    PutStr(iOut, KServiceName);
    ReplyL(KErrNone);
    }

// ---------------------------------------------------------------- files

TInt CAgent::CheckSpace(const TDesC& aPath, TInt aBytes)
    {
    TParsePtrC parse(aPath);
    if (parse.Drive().Length() == 0)
        return KErrBadName;              // the PC always sends full paths
    TInt drive;
    TInt err = RFs::CharToDrive(parse.Drive()[0], drive);
    if (err != KErrNone)
        return err;
    TVolumeInfo vol;
    err = iFs.Volume(vol, drive);
    if (err != KErrNone)
        return err;                      // e.g. no memory card: KErrNotReady
    TInt reserve = (drive == EDriveC) ? KReserveC : KReserveOther;
    // existing file of the same name is replaced, so its size becomes free again
    TEntry entry;
    TInt existing = 0;
    if (iFs.Entry(aPath, entry) == KErrNone)
        existing = entry.iSize;
    TInt64 needed = TInt64(aBytes) + TInt64(reserve) - TInt64(existing);
    if (vol.iFree < needed)
        return KErrDiskFull;
    return KErrNone;
    }

TUint32 CAgent::FileCrc(RFile& aFile, TInt& aSize)
    {
    TUint32 crc = 0;
    aSize = 0;
    TPtr8 buf = iOutBuf->Des();   // borrowed: only the reply header follows
    for (;;)
        {
        buf.SetLength(0);
        if (aFile.Read(buf, 4096) != KErrNone || buf.Length() == 0)
            break;
        crc = Crc(crc, buf);
        aSize += buf.Length();
        }
    buf.Zero();
    return crc;
    }

void CAgent::StatL(TReader& aIn)
    {
    TFileName path;
    aIn.Str(path);
    if (aIn.Error() != KErrNone)
        {
        ReplyL(aIn.Error());
        return;
        }
    TEntry entry;
    TInt err = iFs.Entry(path, entry);
    if (err != KErrNone)
        {
        ReplyL(err);
        return;
        }
    TUint32 crc = 0;
    TInt size = entry.iSize;
    if (!entry.IsDir())
        {
        RFile file;
        err = file.Open(iFs, path, EFileRead | EFileShareReadersOnly);
        if (err == KErrInUse)
            err = file.Open(iFs, path, EFileRead | EFileShareAny);
        if (err != KErrNone)
            {
            ReplyL(err);
            return;
            }
        crc = FileCrc(file, size);
        file.Close();
        }
    iOut.Zero();
    Put32(iOut, size);
    Put32(iOut, crc);
    Put32(iOut, entry.iAtt);
    ReplyL(KErrNone);
    }

void CAgent::AbortPut()
    {
    if (iPutOpen)
        {
        iPutFile.Close();
        iFs.Delete(iPutTemp);
        iPutOpen = EFalse;
        }
    }

void CAgent::PutBeginL(TReader& aIn)
    {
    AbortPut();
    aIn.Str(iPutPath);
    iPutSize = aIn.U32();
    iPutExpectedCrc = aIn.U32();
    if (aIn.Error() != KErrNone || iPutPath.Length() + KTempSuffix().Length() > KMaxFileName)
        {
        ReplyL(KErrBadName);
        return;
        }
    TInt err = CheckSpace(iPutPath, iPutSize);
    if (err == KErrNone)
        {
        TParsePtrC parse(iPutPath);
        err = iFs.MkDirAll(parse.DriveAndPath());
        if (err == KErrAlreadyExists)
            err = KErrNone;
        }
    if (err == KErrNone)
        {
        iPutTemp = iPutPath;
        iPutTemp.Append(KTempSuffix);
        err = iPutFile.Replace(iFs, iPutTemp, EFileWrite | EFileShareExclusive);
        }
    if (err == KErrNone)
        {
        iPutOpen = ETrue;
        iPutCrc = 0;
        iPutReceived = 0;
        }
    ReplyL(err);
    }

void CAgent::PutDataL(TReader& aIn)
    {
    if (!iPutOpen)
        {
        ReplyL(KErrNotReady);
        return;
        }
    TPtrC8 data = aIn.Rest();
    if (iPutReceived + data.Length() > iPutSize)
        {
        AbortPut();
        ReplyL(KErrOverflow);
        return;
        }
    TInt err = iPutFile.Write(data);
    if (err != KErrNone)
        {
        AbortPut();
        ReplyL(err);
        return;
        }
    iPutCrc = Crc(iPutCrc, data);
    iPutReceived += data.Length();
    ReplyL(KErrNone);
    }

void CAgent::PutEndL()
    {
    if (!iPutOpen)
        {
        ReplyL(KErrNotReady);
        return;
        }
    TInt err = iPutFile.Flush();
    iPutFile.Close();
    iPutOpen = EFalse;
    if (err == KErrNone && (iPutReceived != iPutSize || iPutCrc != iPutExpectedCrc))
        err = KErrCorrupt;
    if (err == KErrNone)
        {
        err = iFs.Delete(iPutPath);
        if (err == KErrInUse || err == KErrAccessDenied)
            {
            // the program we started still has it open
            KillProgram();
            err = iFs.Delete(iPutPath);
            }
        if (err == KErrNotFound || err == KErrPathNotFound)
            err = KErrNone;
        }
    if (err == KErrNone)
        err = iFs.Rename(iPutTemp, iPutPath);
    if (err != KErrNone)
        iFs.Delete(iPutTemp);
    ReplyL(err);
    }

void CAgent::DeleteL(TReader& aIn)
    {
    TFileName path;
    aIn.Str(path);
    TInt err = aIn.Error();
    if (err == KErrNone)
        {
        TEntry entry;
        err = iFs.Entry(path, entry);
        if (err == KErrNone)
            {
            if (entry.IsDir())
                {
                if (path.Length() && path[path.Length() - 1] != '\\' && path.Length() < KMaxFileName)
                    path.Append('\\');
                err = iFs.RmDir(path);
                }
            else
                {
                if (entry.IsReadOnly())
                    iFs.SetAtt(path, 0, KEntryAttReadOnly);
                err = iFs.Delete(path);
                }
            }
        }
    ReplyL(err);
    }

void CAgent::MkDirL(TReader& aIn)
    {
    TFileName path;
    aIn.Str(path);
    TInt err = aIn.Error();
    if (err == KErrNone)
        {
        if (path.Length() && path[path.Length() - 1] != '\\' && path.Length() < KMaxFileName)
            path.Append('\\');
        err = iFs.MkDirAll(path);
        if (err == KErrAlreadyExists)
            err = KErrNone;
        }
    ReplyL(err);
    }

void CAgent::ListL(TReader& aIn)
    {
    TFileName path;
    aIn.Str(path);
    TInt err = aIn.Error();
    if (err != KErrNone)
        {
        ReplyL(err);
        return;
        }
    if (path.Length() && path[path.Length() - 1] != '\\' && path.Length() < KMaxFileName)
        path.Append('\\');
    CDir* dir = NULL;
    err = iFs.GetDir(path, KEntryAttMaskSupported, ESortByName | EDirsFirst, dir);
    if (err != KErrNone)
        {
        ReplyL(err);
        return;
        }
    TInt total = dir->Count();
    TInt n = 0;
    Put32(iOut, 0);
    for (TInt i = 0; i < total; i++)
        {
        const TEntry& e = (*dir)[i];
        if (iOut.Length() + 9 + 2 * e.iName.Length() > iOut.MaxLength())
            break;                       // the rest does not fit: the PC sees fewer entries
        Put8(iOut, e.IsDir() ? 1 : 0);
        Put32(iOut, e.iSize);
        PutStr(iOut, e.iName);
        n++;
        }
    delete dir;
    iOut[0] = (TUint8)(n & 0xFF);
    iOut[1] = (TUint8)((n >> 8) & 0xFF);
    ReplyL(KErrNone);
    }

void CAgent::GetL(TReader& aIn)
    {
    TFileName path;
    aIn.Str(path);
    TInt offset = aIn.U32();
    TInt len = aIn.U32();
    TInt err = aIn.Error();
    if (err == KErrNone && (len < 0 || len > KMaxPayload - 16))
        err = KErrArgument;
    RFile file;
    if (err == KErrNone)
        {
        err = file.Open(iFs, path, EFileRead | EFileShareReadersOnly);
        if (err == KErrInUse)
            err = file.Open(iFs, path, EFileRead | EFileShareAny);
        }
    if (err != KErrNone)
        {
        ReplyL(err);
        return;
        }
    TInt size = 0;
    file.Size(size);
    Put32(iOut, size);
    TPtr8 data((TUint8*)iOut.Ptr() + 4, 0, iOut.MaxLength() - 4);
    err = file.Seek(ESeekStart, offset);
    if (err == KErrNone)
        err = file.Read(data, len);
    file.Close();
    iOut.SetLength(4 + data.Length());
    ReplyL(err);
    }

// ---------------------------------------------------------------- programs

void CAgent::KillProgram()
    {
    if (!iProcessOpen)
        return;
    if (iLogonStatus == KRequestPending)
        iProcess.Kill(KErrCancel);
    User::WaitForRequest(iLogonStatus);   // the logon completes when the process dies
    iProcess.Close();
    iProcessOpen = EFalse;
    DebugReset();
    }

void CAgent::ProgramExitedL()
    {
    // iLogonStatus has completed and its signal was taken by WaitForAnyRequest()
    TExitType type = iProcess.ExitType();
    TInt reason = iProcess.ExitReason();
    TExitCategoryName category = iProcess.ExitCategory();
    iProcess.Close();
    iProcessOpen = EFalse;
    DebugReset();
    if (!iServing)
        return;                          // no PC connected: nothing to report
    TBuf8<128> ev;
    Put32(ev, iProgramId);
    Put8(ev, (TUint)type);
    Put32(ev, (TUint)reason);
    PutStr(ev, category);
    TRAPD(ignore, SendFrameL(KNlChanProcess, KNlExited, 0, ev));
    }

void CAgent::StartL(TReader& aIn, TBool aDebug)
    {
    TFileName path;
    TBuf<256> args;
    aIn.Str(path);
    aIn.Str(args);
    TInt err = aIn.Error();
    if (err != KErrNone)
        {
        ReplyL(err);
        return;
        }
    KillProgram();
    TParsePtrC parse(path);
    TThreadId tid;
    if (aDebug)
        {
        TRAP(err, EnsureDebugL());
        if (err == KErrNone && parse.Ext().CompareF(_L(".app")) == 0)
            err = KErrNotSupported;       // debugging .app files: not yet
        if (err != KErrNone)
            {
            ReplyL(err);
            return;
            }
        }
    if (parse.Ext().CompareF(_L(".app")) == 0)
        {
        // .app files are DLLs: apparc starts them in their own process
        RApaLsSession ls;
        err = ls.Connect();
        if (err == KErrNone)
            {
            CApaCommandLine* cmd = NULL;
            TRAP(err, cmd = CApaCommandLine::NewL());
            if (err == KErrNone)
                {
                TRAP(err, cmd->SetLibraryNameL(path));
                if (err == KErrNone && args.Length())
                    TRAP(err, cmd->SetDocumentNameL(args));
                if (err == KErrNone)
                    {
                    cmd->SetCommandL(EApaCommandRun);
                    err = ls.StartApp(*cmd, tid);
                    }
                delete cmd;
                }
            ls.Close();
            }
        if (err == KErrNone)
            {
            RThread thread;
            err = thread.Open(tid);
            if (err == KErrNone)
                {
                err = thread.Process(iProcess);
                thread.Close();
                }
            }
        }
    else
        {
        err = iProcess.Create(path, args);
        if (err == KErrNone && aDebug)
            {
            // the stub in the program attaches when its id matches (Debug builds only)
            DebugReset();
            iBox->iTargetPid = iProcess.Id();
            iBox->iState = KNlDbgWanted;
            }
        if (err == KErrNone)
            iProcess.Resume();
        }
    if (err == KErrNone)
        {
        iProcessOpen = ETrue;
        iProgramId = iProcess.Id();
        iProcess.Logon(iLogonStatus);
        Put32(iOut, iProgramId);
        }
    ReplyL(err);
    }

// ---------------------------------------------------------------- debugging

void CAgent::EnsureDebugL()
    {
    if (iDbgReady)
        return;
    TInt err = iDbgChunk.CreateGlobal(KNlDbgChunk, KNlDbgChunkSize, KNlDbgChunkSize);
    if (err == KErrAlreadyExists)
        err = iDbgChunk.OpenGlobal(KNlDbgChunk, EFalse);
    User::LeaveIfError(err);
    iBox = (TNlDbgBox*)iDbgChunk.Base();
    Mem::FillZ(iBox, sizeof(TNlDbgBox));
    iBox->iMagic = KNlDbgMagic;
    iBox->iVersion = KNlDbgVersion;
    err = iDbgToStub.CreateGlobal(KNlDbgToStub, 0);
    if (err == KErrAlreadyExists)
        err = iDbgToStub.OpenGlobal(KNlDbgToStub);
    User::LeaveIfError(err);
    err = iDbgToAgent.CreateGlobal(KNlDbgToAgent, 0);
    if (err == KErrAlreadyExists)
        err = iDbgToAgent.OpenGlobal(KNlDbgToAgent);
    User::LeaveIfError(err);
    User::LeaveIfError(iDbgArmed.CreateLocal(0));
    iDbgStatus = KRequestPending;
    TDbgWaiter* w = new (ELeave) TDbgWaiter;
    w->iMain = RThread().Id();
    w->iStatus = &iDbgStatus;
    w->iToAgent = &iDbgToAgent;
    w->iArmed = &iDbgArmed;
    RThread waiter;
    err = waiter.Create(_L("NGLinkDbgWait"), DbgWaiter, 0x1000, NULL, w);
    if (err != KErrNone)
        {
        delete w;
        User::Leave(err);
        }
    waiter.Resume();
    waiter.Close();
    iDbgReady = ETrue;
    }

void CAgent::DebugReset()
    {
    if (!iDbgReady)
        return;
    iBox->iState = KNlDbgIdle;
    iBox->iTargetPid = 0;
    iBox->iToStub.iBusy = 0;
    }

void CAgent::DebugRequestL()
    {
    if (!iDbgReady || iBox->iState != KNlDbgAttached || iPayload.Length() > KNlDbgMaxData)
        {
        ReplyL(iDbgReady && iPayload.Length() > KNlDbgMaxData ? KErrTooBig : KErrNotReady);
        return;
        }
    TNlDbgSlot& slot = iBox->iToStub;
    for (TInt i = 0; slot.iBusy && i < 1000; i++)
        User::After(2000);            // the stub takes the previous request first
    if (slot.iBusy)
        {
        ReplyL(KErrServerBusy);
        return;
        }
    slot.iType = iType;
    slot.iSeq = iSeq;
    slot.iLength = iPayload.Length();
    Mem::Copy(slot.iData, iPayload.Ptr(), iPayload.Length());
    slot.iBusy = 1;
    iDbgToStub.Signal();              // the stub replies itself, through DebugEventL()
    }

void CAgent::DebugEventL()
    {
    // iDbgStatus has completed and its signal was taken by WaitForAnyRequest()
    TNlDbgSlot& slot = iBox->iToAgent;
    TBool have = slot.iBusy && slot.iLength <= (TUint32)KNlDbgMaxData;
    TUint type = slot.iType, seq = slot.iSeq;
    TPtrC8 data(slot.iData, have ? slot.iLength : 0);
    TInt err = KErrNone;
    if (have && iServing)
        TRAP(err, SendFrameL(KNlChanDebug, type, seq, data));
    slot.iBusy = 0;
    iDbgStatus = KRequestPending;
    iDbgArmed.Signal();
    User::LeaveIfError(err);
    }

void CAgent::InstallL(TReader& aIn)
    {
    TFileName path;
    aIn.Str(path);
    TInt err = aIn.Error();
    if (err == KErrNone)
        {
        RApaLsSession ls;
        err = ls.Connect();
        if (err == KErrNone)
            {
            TThreadId tid;
            err = ls.StartDocument(path, tid);
            ls.Close();
            }
        }
    ReplyL(err);
    }

// ---------------------------------------------------------------- entry point

static void MainL()
    {
    CAgent* agent = new (ELeave) CAgent;
    CleanupStack::PushL(agent);
    agent->ConstructL();
    agent->RunL();
    CleanupStack::PopAndDestroy(agent);
    }

GLDEF_C TInt E32Main()
    {
    // only one agent: the installer and the boot starter may both start it
    RMutex mutex;
    if (mutex.CreateGlobal(KMutexName) != KErrNone)
        return KErrAlreadyExists;
    CTrapCleanup* cleanup = CTrapCleanup::New();
    TInt err = KErrNoMemory;
    if (cleanup)
        {
        TRAP(err, MainL());
        delete cleanup;
        }
    mutex.Close();
    return err;
    }
