_Atomic int g_latepool_n;
void late_use(uint64_t a, uint64_t n) { abort(); }
void shp_bind_slow(int k, uint64_t a, uint64_t n) { abort(); }
