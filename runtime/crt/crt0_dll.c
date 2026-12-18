/*
 * _E32Dll - DLL entry point (replaces edll.lib).  EKA1 DLLs may not have
 * writable static data, so there is nothing to construct; an optional user
 * hook E32Dll(TDllReason) is called if present.
 */
extern int clang_E32Dll(int reason) __asm__("_Z6E32Dll10TDllReason") __attribute__((weak));
extern int gcc2_E32Dll(int reason) __asm__("E32Dll__F10TDllReason") __attribute__((weak));

int _E32Dll(int reason) __attribute__((used));

int _E32Dll(int reason)
{
    if (clang_E32Dll)
        return clang_E32Dll(reason);
    if (gcc2_E32Dll)
        return gcc2_E32Dll(reason);
    return 0; /* KErrNone */
}
