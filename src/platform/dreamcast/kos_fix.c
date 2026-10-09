/* kos_fix.c - a real mutex_lock for libstdc++ / libgcc.
 *
 * This KOS made mutex_lock a static inline. GCC's runtime still calls it as a
 * function, and without this definition the linker takes a failing weak stub
 * from libgcc.a(fake-kos.o): every C++ program then dies before main with
 * "Thread stack underrun". This file must NOT include <kos/mutex.h>.
 */
struct kos_mutex;
int mutex_lock_timed(struct kos_mutex* m, int timeout);

int mutex_lock(struct kos_mutex* m)
{
    return mutex_lock_timed(m, 0);
}
