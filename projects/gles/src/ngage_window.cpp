/* @file ngage_window.cpp
 *
 * Full-screen window for EGL, without the application framework.
 *
 * EGL on Symbian renders into an RWindow, a C++ class of the window server
 * client API, so this small part is C++ and offers a C interface
 * (ngage_window.h) to the rest of the program.  It is compiled by the GCC2
 * backend.
 *
 * Rasteroid's libEGL draws through the CONE environment (CCoeEnv::Static():
 * screen device, window gc), so a CCoeEnv is created here even though the
 * program has no application framework.  CCoeEnv also installs the active
 * scheduler that EGL's direct screen access needs.  Its own window server
 * event request is cancelled: this program polls the events itself.
 *
 */

#include <coemain.h>
#include <e32base.h>
#include <e32keys.h>
#include <w32std.h>

#include "ngage_window.h"

class CNGageWindow : public CBase
{
public:
    CCoeEnv*       iEnv;
    RWindow        iWindow;
    TRequestStatus iStatus;
    TBool          iWindowOpen;
    TBool          iEventsArmed;
};

static CNGageWindow* g_win = 0;

static int bits_of(TDisplayMode mode)
{
    switch (mode)
    {
        case EGray2:    return 1;
        case EGray4:    return 2;
        case EGray16:
        case EColor16:  return 4;
        case EGray256:
        case EColor256: return 8;
        case EColor4K:  return 12;
        case EColor64K: return 16;
        case EColor16M: return 24;
        default:        return 12;
    }
}

static ngage_key key_of(TInt scan_code)
{
    switch (scan_code)
    {
        case EStdKeyUpArrow:    return NGAGE_KEY_UP;
        case EStdKeyDownArrow:  return NGAGE_KEY_DOWN;
        case EStdKeyLeftArrow:  return NGAGE_KEY_LEFT;
        case EStdKeyRightArrow: return NGAGE_KEY_RIGHT;
        case EStdKeyDevice3:    return NGAGE_KEY_SELECT;
        case EStdKeyDevice0:    return NGAGE_KEY_SOFTLEFT;
        case EStdKeyDevice1:    return NGAGE_KEY_SOFTRIGHT;
        case EStdKeyBackspace:  return NGAGE_KEY_CLEAR;
        case '5':               return NGAGE_KEY_5;
        case '7':               return NGAGE_KEY_7;
        default:                return NGAGE_KEY_OTHER;
    }
}

extern "C" int ngage_window_open(ngage_window_info* info)
{
    CNGageWindow* w;
    CCoeEnv* env;
    TSize size;
    TInt err;

    if (g_win || !info)
    {
        return -1;
    }

    w = new CNGageWindow; /* CBase::operator new zero-fills */
    if (!w)
    {
        return -1;
    }
    g_win = w;

    /* window server session, root window group, screen device, active scheduler */
    env = new CCoeEnv;
    if (!env)
    {
        ngage_window_close();
        return -1;
    }
    TRAP(err, env->ConstructL(ETrue));
    if (err != KErrNone)
    {
        delete env;
        ngage_window_close();
        return -1;
    }
    w->iEnv = env;
    env->Cancel(); /* we read the window server events ourselves */

    env->RootWin().SetOrdinalPosition(0); /* bring to front: receives the key events */

    w->iWindow = RWindow(env->WsSession());
    if (w->iWindow.Construct(env->RootWin(), (TUint32)w) != KErrNone)
    {
        ngage_window_close();
        return -1;
    }
    w->iWindowOpen = ETrue;

    size = env->ScreenDevice()->SizeInPixels();
    w->iWindow.SetRequiredDisplayMode(env->ScreenDevice()->DisplayMode());
    w->iWindow.SetExtent(TPoint(0, 0), size);
    w->iWindow.Activate();

    env->WsSession().EventReady(&w->iStatus);
    w->iEventsArmed = ETrue;
    env->WsSession().Flush();

    info->native_window = &w->iWindow;
    info->width         = size.iWidth;
    info->height        = size.iHeight;
    info->color_bits    = bits_of(env->ScreenDevice()->DisplayMode());
    return 0;
}

extern "C" int ngage_window_poll(ngage_event* ev)
{
    CNGageWindow* w = g_win;

    if (!w || !w->iEventsArmed || !ev)
    {
        return 0;
    }

    while (w->iStatus != KRequestPending)
    {
        TWsEvent event;
        RWsSession& ws = w->iEnv->WsSession();

        /* the request has completed: consume its signal, fetch, re-arm */
        User::WaitForRequest(w->iStatus);
        ws.GetEvent(event);
        ws.EventReady(&w->iStatus);

        switch (event.Type())
        {
            case EEventKeyDown:
                ev->type = NGAGE_EVENT_KEY_DOWN;
                ev->key  = key_of(event.Key()->iScanCode);
                return 1;
            case EEventKeyUp:
                ev->type = NGAGE_EVENT_KEY_UP;
                ev->key  = key_of(event.Key()->iScanCode);
                return 1;
            case EEventFocusLost:
                ev->type = NGAGE_EVENT_FOCUS_LOST;
                ev->key  = NGAGE_KEY_NONE;
                return 1;
            case EEventFocusGained:
                ev->type = NGAGE_EVENT_FOCUS_GAINED;
                ev->key  = NGAGE_KEY_NONE;
                return 1;
            default:
                break;
        }
    }
    return 0;
}

extern "C" void ngage_window_yield(int microseconds)
{
    User::ResetInactivityTime();
    User::After(microseconds > 0 ? microseconds : 0);
}

extern "C" void ngage_window_close(void)
{
    CNGageWindow* w = g_win;

    if (!w)
    {
        return;
    }

    if (w->iEventsArmed)
    {
        w->iEnv->WsSession().EventReadyCancel();
        User::WaitForRequest(w->iStatus);
    }
    if (w->iWindowOpen)
    {
        w->iWindow.Close();
    }
    if (w->iEnv)
    {
        w->iEnv->DestroyEnvironment(); /* deletes the CCoeEnv */
    }

    delete w;
    g_win = 0;
}
