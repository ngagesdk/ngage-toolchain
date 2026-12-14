/*
 * _E32Startup - process entry point for N-Gage (EKA1) executables built
 * with the modern toolchain.  Replaces eexe.lib/UC_EXE.o from the SDK.
 *
 * Calls static constructors (.init_array), then the first program entry
 * that exists, in this order:
 *   TInt E32Main()            compiled by clang   (_Z7E32Mainv)
 *   TInt E32Main()            compiled by GCC2    (E32Main__Fv)
 *   int  main(int, char**)    plain C/C++ program
 * and finally runs atexit handlers and static destructors.
 *
 * For plain main() programs a CTrapCleanup (the Symbian cleanup stack) is
 * installed first so that leaving SDK functions can be used safely.
 */
typedef void (*ngage_fn)(void);

extern ngage_fn __init_array_start[], __init_array_end[];
extern ngage_fn __fini_array_start[], __fini_array_end[];

extern int clang_E32Main(void) __asm__("_Z7E32Mainv") __attribute__((weak));
extern int gcc2_E32Main(void) __asm__("E32Main__Fv") __attribute__((weak));
extern int main(int argc, char **argv) __attribute__((weak));

/* EUSER imports (GCC2 names resolve through the generated import library) */
extern void *CTrapCleanup_New(void) __asm__("New__12CTrapCleanup");

void __ngage_run_atexit(void);
void __ngage_cbase_delete(void *obj);

int _E32Startup(void) __attribute__((used));

/* The ngage-link debug stub, linked into Debug builds (device/ngagelink/stub).
 * When ngage-link debugs this program it returns where the start-up goes on:
 * the same code, copied to memory where breakpoints can be written. */
extern void *__ngage_debugstub_start(void *cont) __attribute__((weak));

static int startup(void);

int _E32Startup(void)
{
    if (__ngage_debugstub_start) {
        int (*cont)(void) = (int (*)(void))__ngage_debugstub_start((void *)startup);
        if (cont)
            return cont();
    }
    return startup();
}

static int startup(void)
{
    int r;
    ngage_fn *f;
    for (f = __init_array_start; f < __init_array_end; ++f)
        (*f)();
    if (clang_E32Main)
        r = clang_E32Main();
    else if (gcc2_E32Main)
        r = gcc2_E32Main();
    else if (main) {
        char arg0[4] = {'a', 'p', 'p', 0};
        char *argv[2];
        void *cleanup = CTrapCleanup_New();
        argv[0] = arg0;
        argv[1] = 0;
        r = main(1, argv);
        if (cleanup)
            __ngage_cbase_delete(cleanup);
    } else
        r = -1; /* KErrNotFound */
    __ngage_run_atexit();
    for (f = __fini_array_end; f > __fini_array_start;)
        (*--f)();
    return r;
}
