// cxa_guard.cpp - the C++ runtime's guards for function-local statics, ours in place of libstdc++'s.
// (From the Tiberian Sun port. RE1 met it on the Saturn merge: TextureLoader.cpp's static std::vector.)
// The toolchain's libstdc++ takes these through KOS's kthread_once, whose once-control it was built
// against a different layout of: the first guard any code reaches (a throw does, inside the runtime)
// trips "m->type <= MUTEX_TYPE_RECURSIVE" in mutex_trylock_thd and the program aborts. These use one
// KOS recursive mutex, set up by its own initializer, so they are as thread-safe as the originals.
#include <kos.h>
#include <stdint.h>

namespace {
mutex_t g_guard = RECURSIVE_MUTEX_INITIALIZER;
}

extern "C" {

// The guard's first byte is set once the static is built (the Itanium C++ ABI's rule).
int __cxa_guard_acquire(int64_t* guard)
{
    if (*(volatile char*)guard) return 0;
    mutex_lock(&g_guard);
    if (*(volatile char*)guard) {
        mutex_unlock(&g_guard);
        return 0;
    }
    return 1;   // the caller builds the static, then releases (or aborts on a throw)
}

void __cxa_guard_release(int64_t* guard)
{
    *(volatile char*)guard = 1;
    mutex_unlock(&g_guard);
}

void __cxa_guard_abort(int64_t*)
{
    mutex_unlock(&g_guard);
}

}
