/* Minimal freestanding C++17 runtime for CardputerOS (owner: kernel).
 *
 * C++ modules compile with $(CROSS)g++ -fno-exceptions -fno-rtti
 * -fno-threadsafe-statics -fno-use-cxa-atexit against include/cpp (see
 * tools/build.py).  No libstdc++ runtime is linked; these are the only
 * symbols such code can reference at link time:
 *
 *   - plain operator new / delete, backed by the CardputerOS heap (the draw
 *     paths themselves never allocate; ShapoGFX works from caller arenas).
 *   - __cxa_pure_virtual: calling an unimplemented pure virtual is a bug.
 *   - __cxa_atexit / __cxa_finalize / __dso_handle: global destructors have
 *     nowhere to run in a bare-metal OS, so registration is a no-op.
 */
#include <new>
#include <stddef.h>
extern "C" {
#include <cz/kernel.h>
#include <cz/mem.h>
}

void *operator new(std::size_t count) { return cz_malloc(count ? count : 1); }
void *operator new[](std::size_t count) { return cz_malloc(count ? count : 1); }
void operator delete(void *ptr) noexcept { cz_free(ptr); }
void operator delete[](void *ptr) noexcept { cz_free(ptr); }
void operator delete(void *ptr, std::size_t) noexcept { cz_free(ptr); }
void operator delete[](void *ptr, std::size_t) noexcept { cz_free(ptr); }

extern "C" void __cxa_pure_virtual(void) { cz_panic("pure virtual called"); }
__attribute__((noreturn)) void __cxa_vec_cleanup(void *, std::size_t, std::size_t, void (*)(void *))
{
    cz_panic("vec cleanup unsupported");
}

extern "C" int __cxa_atexit(void (*)(void *), void *, void *) { return 0; }
extern "C" void __cxa_finalize(void *) {}
extern "C" char __dso_handle;
