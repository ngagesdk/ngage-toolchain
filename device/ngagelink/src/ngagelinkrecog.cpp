/*
 * ngagelink.mdl: starts the ngage-link agent when the phone boots.
 *
 * S60 1st edition has no start-up list for third-party programs, but the
 * application architecture server loads every recognizer in
 * \system\recogs\ on every drive at boot.  This recognizer recognises no
 * data at all; a helper thread starts ngagelinksrv.exe a few seconds later,
 * so the boot itself is never delayed. For emulator use, an optional file
 * on E: requests an application instead of the Bluetooth agent.
 *
 * It is installed on the same drive as the agent (normally the memory
 * card), so taking the card out always disables it.
 */
#include <e32base.h>
#include <e32svr.h>
#include <f32file.h>
#include <apmrec.h>
#include <apmstd.h>
#include <apgcli.h>
#include <apacmdln.h>

#include "ngagelink.h"

const TInt KStartDelay = 5 * 1000000;    // 5 s after the recognizers are loaded

class CNGageLinkRecognizer : public CApaDataRecognizerType
    {
public:
    CNGageLinkRecognizer() : CApaDataRecognizerType(TUid::Uid(KNlUidRecognizer), CApaDataRecognizerType::ELow)
        {
        iCountDataTypes = 0;
        }
    TUint PreferredBufSize()
        {
        return 0;
        }
    TDataType SupportedDataTypeL(TInt /*aIndex*/) const
        {
        return TDataType();
        }
private:
    void DoRecognizeL(const TDesC& /*aName*/, const TDesC8& /*aBuffer*/)
        {
        iConfidence = ENotRecognized;
        }
    };

static TInt StartApplication(const TDesC& aPath)
    {
    TParsePtrC parsed(aPath);
    if (parsed.Ext().CompareF(_L(".exe")) == 0)
        {
        RProcess process;
        TInt err = process.Create(aPath, KNullDesC);
        if (err == KErrNone)
            {
            process.Resume();
            process.Close();
            }
        return err;
        }
    if (parsed.Ext().CompareF(_L(".app")) != 0)
        return KErrNotSupported;

    RApaLsSession session;
    TInt err = session.Connect();
    if (err == KErrNone)
        {
        CApaCommandLine* command = NULL;
        TRAP(err, command = CApaCommandLine::NewL());
        if (err == KErrNone)
            {
            TRAP(err, command->SetLibraryNameL(aPath));
            if (err == KErrNone)
                TRAP(err, command->SetCommandL(EApaCommandRun));
            if (err == KErrNone)
                {
                TThreadId tid;
                err = session.StartApp(*command, tid);
                }
            delete command;
            }
        session.Close();
        }
    return err;
    }

static TInt LaunchRequest(RFs& aFs, TBool& aPresent)
    {
    _LIT(KRequest, "E:\\ngage-emu\\launch.txt");
    RFile file;
    TInt err = file.Open(aFs, KRequest, EFileRead | EFileShareReadersOnly);
    if (err == KErrNotFound || err == KErrPathNotFound || err == KErrNotReady)
        return KErrNone;
    aPresent = ETrue;
    if (err != KErrNone)
        return err;

    TInt size = 0;
    err = file.Size(size);
    TBuf8<KMaxFileName> bytes;
    if (err == KErrNone && (size <= 0 || size > bytes.MaxLength()))
        err = KErrArgument;
    if (err == KErrNone)
        err = file.Read(bytes);
    file.Close();
    if (err != KErrNone)
        return err;
    if (bytes.Length() != size)
        return KErrCorrupt;
    while (bytes.Length() && (bytes[bytes.Length() - 1] == '\r' || bytes[bytes.Length() - 1] == '\n'))
        bytes.SetLength(bytes.Length() - 1);
    for (TInt i = 0; i < bytes.Length(); i++)
        if (bytes[i] < 32 || bytes[i] > 126)
            return KErrArgument;
    TFileName path;
    path.Copy(bytes);
    if (path.Length() < 4 || path.Left(3).CompareF(_L("E:\\")) != 0)
        return KErrArgument;
    err = StartApplication(path);
    RDebug::Print(_L("ngage-emu: launch %S returned %d"), &path, err);
    return err;
    }

static TInt StarterThread(TAny* /*aPtr*/)
    {
    User::After(KStartDelay);
    CTrapCleanup* cleanup = CTrapCleanup::New();
    if (!cleanup)
        {
        User::InfoPrint(_L("ngage-emu: out of memory"));
        return KErrNoMemory;
        }
    RFs fs;
    TInt err = fs.Connect();
    TBool requested = EFalse;
    if (err == KErrNone)
        {
        err = LaunchRequest(fs, requested);
        fs.Close();
        }
    if (err != KErrNone)
        {
        TBuf<64> message;
        message.Format(_L("ngage-emu: launch error %d"), err);
        User::InfoPrint(message);
        RDebug::Print(_L("%S"), &message);
        delete cleanup;
        return err;
        }
    delete cleanup;
    if (requested)
        return KErrNone;

    // the memory card first, where the installer puts the agent by default
    _LIT(KAgentPath, "?:\\system\\programs\\ngagelinksrv.exe");
    const char drives[] = { 'E', 'D', 'C', 0 };
    for (TInt i = 0; drives[i]; i++)
        {
        TFileName path(KAgentPath);
        path[0] = drives[i];
        RProcess process;
        if (process.Create(path, KNullDesC) == KErrNone)
            {
            process.Resume();
            process.Close();
            break;
            }
        }
    return KErrNone;
    }

static void StartAgent()
    {
    RThread thread;
    TInt err = thread.Create(_L("NGageLinkStarter"), StarterThread, 0x2000, 0x1000, 0x4000, NULL);
    if (err == KErrNone)
        {
        thread.SetPriority(EPriorityLess);
        thread.Resume();
        thread.Close();
        }
    else
        User::InfoPrint(_L("ngage-link: cannot start helper"));
    }

EXPORT_C CApaDataRecognizerType* CreateRecognizer()
    {
    CApaDataRecognizerType* recognizer = new CNGageLinkRecognizer;
    StartAgent();
    return recognizer;
    }

GLDEF_C TInt E32Dll(TDllReason /*aReason*/)
    {
    return KErrNone;
    }
