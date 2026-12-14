/*
 * ngagelink.mdl: starts the ngage-link agent when the phone boots.
 *
 * S60 1st edition has no start-up list for third-party programs, but the
 * application architecture server loads every recognizer in
 * \system\recogs\ on every drive at boot.  This recognizer recognises no
 * data at all; it only starts ngagelinksrv.exe from a helper thread a few
 * seconds later, so the boot itself is never delayed.  The agent exits at
 * once if it is already running.
 *
 * It is installed on the same drive as the agent (normally the memory
 * card), so taking the card out always disables it.
 */
#include <e32base.h>
#include <apmrec.h>
#include <apmstd.h>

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

static TInt StarterThread(TAny* /*aPtr*/)
    {
    User::After(KStartDelay);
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
