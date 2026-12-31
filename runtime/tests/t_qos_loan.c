// Android's priority lending (plat_android.c, the part between "qos loans begin" and "end", built here against a table of nice values): a lock's owner runs at least at its
// waiters' value until the last of them has the lock, in whatever order they end, and then has its own value again
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include "base/plat.h"
static int nice_of[4] = {-4}, gone[4];   // 0: the lender itself
static int fake_get(int which, id_t id) { (void)which; if (gone[id]) { errno = ESRCH; return -1; } return nice_of[id]; }
static int fake_set(int which, id_t id, int n) { (void)which; if (gone[id]) { errno = ESRCH; return -1; } nice_of[id] = n; return 0; }
#define getpriority fake_get
#define setpriority fake_set
#define pthread_gettid_np(t) ((id_t)(uintptr_t)(t))
#define plat_qos_override_start t_start
#define plat_qos_override_end t_end
static int qos_nice(plat_qos_t q) { return q == PLAT_QOS_USER_INTERACTIVE ? -4 : q == PLAT_QOS_UTILITY ? 10 : 0; }
#include "qos_loan.inc"

int main(void) {
    const plat_qos_t ACT = PLAT_QOS_USER_INTERACTIVE, INI = PLAT_QOS_USER_INITIATED; pthread_t o = (pthread_t)(uintptr_t)1, p = (pthread_t)(uintptr_t)2;
    nice_of[1] = 10; nice_of[2] = -8;
    void *a = t_start(o, ACT, 0); assert(a && nice_of[1] == -4); t_end(a); assert(nice_of[1] == 10);
    assert(!t_start(p, ACT, 0) && nice_of[2] == -8);   // already ahead: nothing to lend
    nice_of[2] = 0; assert(!t_start(p, ACT, 0) && nice_of[2] == 0);   // not behind the others
    a = t_start(o, INI, 0); void *b = t_start(o, ACT, 0); assert(nice_of[1] == -4);   // overlapping, the first ends first
    t_end(a); assert(nice_of[1] == -4); t_end(b); assert(nice_of[1] == 10);
    a = t_start(o, INI, 0); b = t_start(o, ACT, 0); t_end(b); assert(nice_of[1] == 0); t_end(a); assert(nice_of[1] == 10);   // the last ends first
    a = t_start(o, ACT, 0); b = t_start(o, ACT, 0); assert(b); t_end(a); assert(nice_of[1] == -4); t_end(b); assert(nice_of[1] == 10);   // two equal ones
    a = t_start(o, ACT, 0); nice_of[1] = -14; t_end(a); assert(nice_of[1] == -14);   // set by something else meanwhile: left alone
    // A lead thread (at -14): also to an owner of its own class, one step behind itself; not to one as far ahead
    nice_of[0] = -14; nice_of[1] = -4; a = t_start(o, ACT, 1); assert(a && nice_of[1] == -13); t_end(a); assert(nice_of[1] == -4);
    nice_of[1] = 10; a = t_start(o, ACT, 1); assert(nice_of[1] == -13); b = t_start(o, ACT, 0); assert(b && nice_of[1] == -13); t_end(a); assert(nice_of[1] == -4); t_end(b); assert(nice_of[1] == 10);
    nice_of[2] = -14; assert(!t_start(p, ACT, 1) && nice_of[2] == -14);
    nice_of[1] = -4; assert(!t_start(o, ACT, 0) && nice_of[1] == -4);   // not as a lead thread: nothing between equals
    nice_of[1] = 0; a = t_start(o, ACT, 1); assert(!t_start(o, ACT, 0)); t_end(a); assert(nice_of[1] == 0);   // an ordinary loan beside it doesn't outlast it
    nice_of[1] = 10; a = t_start(o, ACT, 1); nice_of[1] = -4; b = t_start(o, ACT, 1); assert(nice_of[1] == -13); t_end(a); t_end(b); assert(nice_of[1] == -4);   // a priority set between two loans stays
    nice_of[0] = -4; assert(!t_start(o, ACT, 1) && nice_of[1] == -4);   // a lead thread that lost its place for being too busy
    nice_of[1] = 10; a = t_start(o, ACT, 0); gone[1] = 1; t_end(a); assert(!t_start(o, ACT, 0) && !g_loans);   // the owner ended
    puts("qos loans: ok");
    return 0;
}
