/* @file ngage_window.h
 *
 * Minimal C interface to a full-screen Symbian window for use with EGL.
 * Implemented in ngage_window.cpp (window server objects are C++ classes).
 *
 */

#ifndef NGAGE_WINDOW_H
#define NGAGE_WINDOW_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ngage_window_info
{
    void *native_window; /* RWindow*, pass to eglCreateWindowSurface() */
    int   width;         /* in pixels (176 on the N-Gage) */
    int   height;        /* in pixels (208 on the N-Gage) */
    int   color_bits;    /* bits per pixel of the display mode (12 on the N-Gage) */
} ngage_window_info;

typedef enum ngage_key
{
    NGAGE_KEY_NONE = 0,
    NGAGE_KEY_UP,
    NGAGE_KEY_DOWN,
    NGAGE_KEY_LEFT,
    NGAGE_KEY_RIGHT,
    NGAGE_KEY_SELECT,    /* joystick press */
    NGAGE_KEY_SOFTLEFT,
    NGAGE_KEY_SOFTRIGHT,
    NGAGE_KEY_5,
    NGAGE_KEY_7,
    NGAGE_KEY_CLEAR,     /* "C" key */
    NGAGE_KEY_OTHER
} ngage_key;

typedef enum ngage_event_type
{
    NGAGE_EVENT_KEY_DOWN = 1,
    NGAGE_EVENT_KEY_UP,
    NGAGE_EVENT_FOCUS_LOST, /* another window (call, alarm, menu) is on top: stop drawing */
    NGAGE_EVENT_FOCUS_GAINED
} ngage_event_type;

typedef struct ngage_event
{
    ngage_event_type type;
    ngage_key        key;
} ngage_event;

/* Creates the window. Returns 0 on success. */
int  ngage_window_open(ngage_window_info *info);

/* Non-blocking. Returns 1 and fills *ev while events are pending, else 0. */
int  ngage_window_poll(ngage_event *ev);

/* Gives other threads a chance to run and keeps the backlight on. */
void ngage_window_yield(int microseconds);

void ngage_window_close(void);

#ifdef __cplusplus
}
#endif

#endif /* NGAGE_WINDOW_H */
