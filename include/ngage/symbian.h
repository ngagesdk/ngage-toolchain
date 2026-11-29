/*
 * ngage/symbian.h - helpers for using Symbian SDK objects from clang code.
 *
 * clang compiles C++ with the Itanium ABI; the SDK's DLLs use the Symbian
 * GCC 2.9x ABI.  Calls to non-virtual SDK functions are translated by the
 * import libraries.  Two things need care:
 *
 *  1. Deleting SDK objects: use ngage::Delete(p) instead of `delete p`.
 *     It inspects the vtable at run time: GCC2 vtables start with two zero
 *     words (offset-to-top, no RTTI) and keep the destructor in slot 2 with
 *     an extra "__in_chrg" argument; Itanium vtables (template classes such
 *     as CArrayFixFlat<T> instantiated by clang) start with the destructors.
 *
 *  2. Virtual calls on SDK objects and classes that derive from SDK classes
 *     (CActive, CCoeControl, MCoeControlObserver, ...) must be compiled by the
 *     GCC2 backend (ngage-g++2 / --gcc2).  Keep that glue small and expose a
 *     C or plain C++ interface to the rest of the program.
 */
#ifndef NGAGE_SYMBIAN_H
#define NGAGE_SYMBIAN_H

#ifdef __cplusplus
extern "C" {
#endif
/* returns 1 if the polymorphic object at p has a GCC2 (Symbian) vtable */
int ngage_is_gcc2_object(const void *p);
/* destroy and free a CBase-derived object regardless of which compiler made its vtable */
void ngage_delete_cbase(void *p);
/* address of virtual function `slot` (declaration order, destructor counts as one) of a GCC2 object */
void *__ngage_gcc2_vfunc(void *obj, int slot);
#ifdef __cplusplus
}

namespace ngage {
template <class T> inline void Delete(T *&p)
{
    ngage_delete_cbase((void *)p);
    p = 0;
}
template <class T> inline void Delete(T *const &p) { ngage_delete_cbase((void *)p); }
} /* namespace ngage */
#endif

#endif /* NGAGE_SYMBIAN_H */
