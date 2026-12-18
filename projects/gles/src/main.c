/* @file main.c
 *
 * Spinning cube for the Nokia N-Gage using the SDK's OpenGL ES 1.0
 * (libGLES_CM_NoE) and EGL libraries.
 *
 * All arithmetic uses ngage_real (<ngage/real.h>): Q16.16 fixed point by
 * default, IEEE float when built with -DNGAGE_FIXED_POINT=OFF, from the same
 * source.  GLR() picks the matching OpenGL ES entry point (glRotatex or
 * glRotatef), so values go to GL unconverted in both modes and the default
 * build contains no floating-point code.
 *
 * Controls:
 *   Joystick      change rotation speed
 *   Joystick push reset
 *   5             pause/resume
 *   Right soft/C  quit
 *
 */

#include <EGL/egl.h>
#include <GLES/gl.h>
#include <ngage/real.h>

#include "ngage_window.h"

#if NGAGE_REAL_IS_FIXED
#define GLR(fn)        fn##x /* ngage_real is GLfixed */
#define glClearColorR  glClearColorx
#else
#define GLR(fn)        fn##f /* ngage_real is GLfloat */
#define glClearColorR  glClearColor /* the float version has no "f" suffix */
#endif

#define DEG_360   NGAGE_REAL(360)
#define SPEED_MAX NGAGE_REAL(8)

static ngage_real clamp_real(ngage_real a, ngage_real lo, ngage_real hi)
{
    return a < lo ? lo : (a > hi ? hi : a);
}

/*      3-------2
 *     /|      /|     y
 *    7-------6 |     |
 *    | 0-----|-1     +-- x
 *    |/      |/     /
 *    4-------5     z
 */
static const GLbyte cube_vertices[8 * 3] =
{
    -1, -1, -1,    1, -1, -1,    1,  1, -1,   -1,  1, -1,
    -1, -1,  1,    1, -1,  1,    1,  1,  1,   -1,  1,  1
};

static const GLubyte cube_colors[8 * 4] =
{
      0,   0,   0, 255,   255,   0,   0, 255,   255, 255,   0, 255,     0, 255,   0, 255,
      0,   0, 255, 255,   255,   0, 255, 255,   255, 255, 255, 255,     0, 255, 255, 255
};

/* two counter-clockwise triangles per face, seen from outside */
static const GLubyte cube_indices[6 * 6] =
{
    4, 5, 6,  4, 6, 7, /* front  (+z) */
    1, 0, 3,  1, 3, 2, /* back   (-z) */
    5, 1, 2,  5, 2, 6, /* right  (+x) */
    0, 4, 7,  0, 7, 3, /* left   (-x) */
    7, 6, 2,  7, 2, 3, /* top    (+y) */
    0, 1, 5,  0, 5, 4  /* bottom (-y) */
};

typedef struct app_state
{
    EGLDisplay  display;
    EGLSurface  surface;
    EGLContext  context;
    int         width;
    int         height;
    ngage_real  angle_x; /* degrees */
    ngage_real  angle_y;
    ngage_real  speed_x; /* degrees per frame */
    ngage_real  speed_y;
    int         paused;
    int         has_focus;
    int         running;
} app_state;

static int init_egl(app_state *app, const ngage_window_info *win)
{
    EGLConfig config;
    EGLint    num_configs = 0;
    /* Rasteroid renders in software and converts to the window's display
     * mode itself, so the colour format is left to the implementation. */
    static const EGLint attribs[] =
    {
        EGL_DEPTH_SIZE,   16,
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_NONE
    };

    app->display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (app->display == EGL_NO_DISPLAY)
    {
        return -1;
    }
    if (!eglInitialize(app->display, 0, 0))
    {
        return -2;
    }
    if (!eglChooseConfig(app->display, attribs, &config, 1, &num_configs) || num_configs < 1)
    {
        return -3;
    }

    app->surface = eglCreateWindowSurface(app->display, config, win->native_window, 0);
    if (app->surface == EGL_NO_SURFACE)
    {
        return -4;
    }
    app->context = eglCreateContext(app->display, config, EGL_NO_CONTEXT, 0);
    if (app->context == EGL_NO_CONTEXT)
    {
        return -5;
    }
    if (!eglMakeCurrent(app->display, app->surface, app->surface, app->context))
    {
        return -6;
    }
    return 0;
}

static void shutdown_egl(app_state *app)
{
    if (app->display == EGL_NO_DISPLAY)
    {
        return;
    }
    eglMakeCurrent(app->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (app->context != EGL_NO_CONTEXT)
    {
        eglDestroyContext(app->display, app->context);
    }
    if (app->surface != EGL_NO_SURFACE)
    {
        eglDestroySurface(app->display, app->surface);
    }
    eglTerminate(app->display);
}

static void init_gl(const app_state *app)
{
    /* vertical half-extent of the near plane; horizontal follows the aspect ratio */
    const ngage_real top   = NGAGE_REAL(0.5);
    const ngage_real right = ngage_real_div(ngage_real_mul(top, ngage_real_from_int(app->width)),
                                            ngage_real_from_int(app->height));

    glViewport(0, 0, app->width, app->height);

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    GLR(glFrustum)(-right, right, -top, top, NGAGE_REAL(1), NGAGE_REAL(20));

    glMatrixMode(GL_MODELVIEW);

    glClearColorR(NGAGE_REAL(0.1), NGAGE_REAL(0.1), NGAGE_REAL(0.2), NGAGE_REAL(1));
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
    glShadeModel(GL_SMOOTH);

    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(3, GL_BYTE, 0, cube_vertices);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, cube_colors);
}

static ngage_real wrap_degrees(ngage_real a)
{
    while (a >= DEG_360)
    {
        a -= DEG_360;
    }
    while (a < NGAGE_REAL(0))
    {
        a += DEG_360;
    }
    return a;
}

static void handle_key(app_state *app, ngage_key key)
{
    const ngage_real step = NGAGE_REAL(0.5);

    switch (key)
    {
        case NGAGE_KEY_UP:
            app->speed_x = clamp_real(app->speed_x - step, -SPEED_MAX, SPEED_MAX);
            break;
        case NGAGE_KEY_DOWN:
            app->speed_x = clamp_real(app->speed_x + step, -SPEED_MAX, SPEED_MAX);
            break;
        case NGAGE_KEY_LEFT:
            app->speed_y = clamp_real(app->speed_y - step, -SPEED_MAX, SPEED_MAX);
            break;
        case NGAGE_KEY_RIGHT:
            app->speed_y = clamp_real(app->speed_y + step, -SPEED_MAX, SPEED_MAX);
            break;
        case NGAGE_KEY_SELECT:
            app->angle_x = NGAGE_REAL(0);
            app->angle_y = NGAGE_REAL(0);
            app->speed_x = NGAGE_REAL(1.5);
            app->speed_y = NGAGE_REAL(2);
            break;
        case NGAGE_KEY_5:
            app->paused = !app->paused;
            break;
        case NGAGE_KEY_SOFTRIGHT:
        case NGAGE_KEY_CLEAR:
            app->running = 0;
            break;
        default:
            break;
    }
}

static void draw(const app_state *app)
{
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glLoadIdentity();
    GLR(glTranslate)(NGAGE_REAL(0), NGAGE_REAL(0), NGAGE_REAL(-5));
    GLR(glRotate)(app->angle_x, NGAGE_REAL(1), NGAGE_REAL(0), NGAGE_REAL(0));
    GLR(glRotate)(app->angle_y, NGAGE_REAL(0), NGAGE_REAL(1), NGAGE_REAL(0));

    glDrawElements(GL_TRIANGLES, sizeof(cube_indices), GL_UNSIGNED_BYTE, cube_indices);
}

int main(int argc, char *argv[])
{
    ngage_window_info win;
    ngage_event       ev;
    app_state         app;
    int               result;

    (void)argc;
    (void)argv;

    app.display   = EGL_NO_DISPLAY;
    app.surface   = EGL_NO_SURFACE;
    app.context   = EGL_NO_CONTEXT;
    app.angle_x   = NGAGE_REAL(0);
    app.angle_y   = NGAGE_REAL(0);
    app.speed_x   = NGAGE_REAL(1.5);
    app.speed_y   = NGAGE_REAL(2);
    app.paused    = 0;
    app.has_focus = 1;
    app.running   = 1;

    if (ngage_window_open(&win) != 0)
    {
        return 1;
    }
    app.width  = win.width;
    app.height = win.height;

    result = init_egl(&app, &win);
    if (result != 0)
    {
        shutdown_egl(&app);
        ngage_window_close();
        return 10 - result;
    }

    init_gl(&app);

    while (app.running)
    {
        while (ngage_window_poll(&ev))
        {
            switch (ev.type)
            {
                case NGAGE_EVENT_KEY_DOWN:
                    handle_key(&app, ev.key);
                    break;
                case NGAGE_EVENT_FOCUS_LOST:
                    app.has_focus = 0;
                    break;
                case NGAGE_EVENT_FOCUS_GAINED:
                    app.has_focus = 1;
                    break;
                default:
                    break;
            }
        }

        if (!app.has_focus || app.paused)
        {
            /* the window is covered or the user paused: draw nothing, sleep */
            if (app.has_focus)
            {
                draw(&app);
                eglSwapBuffers(app.display, app.surface);
            }
            ngage_window_yield(100000);
            continue;
        }

        app.angle_x = wrap_degrees(app.angle_x + app.speed_x);
        app.angle_y = wrap_degrees(app.angle_y + app.speed_y);

        draw(&app);
        if (!eglSwapBuffers(app.display, app.surface))
        {
            if (eglGetError() == EGL_CONTEXT_LOST)
            {
                break; /* power management dropped the context */
            }
        }

        ngage_window_yield(1000);
    }

    shutdown_egl(&app);
    ngage_window_close();
    return 0;
}
