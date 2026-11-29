/*
 * Helpers for crossing the Symbian GCC2 C++ ABI boundary from clang code.
 *
 * GCC2 (-fvtable-thunks) vtables start with two header words (offset-to-top,
 * RTTI) and the vptr points at the first header word, so virtual function i
 * lives at byte offset 8 + 4*i.  A virtual destructor occupies a single slot
 * and takes a second "__in_chrg" argument: bit 0 = free storage,
 * bit 1 = destroy as complete object.  For CBase-derived classes the vptr is
 * at offset 0 (CBase has no data members).
 */
typedef void (*gcc2_dtor)(void *self, int in_chrg);

/* delete a CBase-derived object created by Symbian code (CBase dtor is slot 0) */
void __ngage_cbase_delete(void *obj)
{
    void ngage_delete_cbase(void *obj);
    ngage_delete_cbase(obj);
}

/* GCC2 primary vtables begin with offset-to-top (0) and RTTI (0 with -fno-rtti) */
int ngage_is_gcc2_object(const void *p)
{
    void *const *vtbl = *(void *const *const *)p;
    return vtbl[0] == 0 && vtbl[1] == 0;
}

typedef void (*itanium_d0)(void *self);

void ngage_delete_cbase(void *obj)
{
    void **vtbl;
    if (!obj)
        return;
    vtbl = *(void ***)obj;
    if (vtbl[0] == 0 && vtbl[1] == 0)
        ((gcc2_dtor)vtbl[2])(obj, 3);        /* GCC2: single dtor slot, delete + complete */
    else
        ((itanium_d0)vtbl[1])(obj);          /* Itanium: slot 1 is the deleting destructor */
}

/* call virtual function `slot` (0-based, in declaration order) of a GCC2 object */
void *__ngage_gcc2_vfunc(void *obj, int slot)
{
    void **vtbl = *(void ***)obj;
    return vtbl[2 + slot];
}

/* libc-ish helpers clang may emit calls to; EUSER already exports memcpy/memset */
typedef unsigned int size_t;

__attribute__((weak)) void *memmove(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if (d == s || n == 0)
        return dst;
    if (d < s) {
        while (n--)
            *d++ = *s++;
    } else {
        d += n;
        s += n;
        while (n--)
            *--d = *--s;
    }
    return dst;
}

__attribute__((weak)) int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *p = (const unsigned char *)a, *q = (const unsigned char *)b;
    for (; n; --n, ++p, ++q)
        if (*p != *q)
            return *p - *q;
    return 0;
}

__attribute__((weak)) size_t strlen(const char *s)
{
    const char *p = s;
    while (*p)
        ++p;
    return (size_t)(p - s);
}

/* wide-character helpers of the previous toolchain's libc_ngage (16-bit wchar_t) */
typedef unsigned short ngage_wchar;
__attribute__((weak)) size_t wcslen(const ngage_wchar *s)
{
    const ngage_wchar *p = s;
    while (*p)
        ++p;
    return (size_t)(p - s);
}
__attribute__((weak)) ngage_wchar *wcscpy(ngage_wchar *d, const ngage_wchar *s)
{
    ngage_wchar *r = d;
    while ((*d++ = *s++) != 0)
        ;
    return r;
}
__attribute__((weak)) ngage_wchar *wcsncpy(ngage_wchar *d, const ngage_wchar *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; ++i)
        d[i] = s[i];
    for (; i < n; ++i)
        d[i] = 0;
    return d;
}
__attribute__((weak)) int wcscmp(const ngage_wchar *a, const ngage_wchar *b)
{
    while (*a && *a == *b)
        ++a, ++b;
    return (int)*a - (int)*b;
}
__attribute__((weak)) int wcsncmp(const ngage_wchar *a, const ngage_wchar *b, size_t n)
{
    for (; n; --n, ++a, ++b) {
        if (*a != *b)
            return (int)*a - (int)*b;
        if (!*a)
            return 0;
    }
    return 0;
}
