// The clock and the count of host work (dm.h)
#include "base/dm.h"

__thread _Atomic int dm_host_work;
plat_timebase_t dm_timebase;
uint64_t now_ns(void) { return dm_now_ns(); }
