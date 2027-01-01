static void setup(uint64_t mid, uint64_t end) {
    assert(!g_njoin && !atomic_load(&g_join_n));
    g_npool = 1;
    static uintptr_t starts[4];
    starts[0] = 0; starts[1] = 16*M; starts[2] = mid;
    g_pool[0] = (pool_ent){.id=1,.lazy=1,.segs={starts,3,4}};
    exported = 0;
    g_nsg = 3;
    g_sg[0] = (seg_t){0,16*M,.refs=1};
    g_sg[1] = (seg_t){16*M,mid,.refs=1};
    g_sg[2] = (seg_t){mid,end,.refs=1};
    V.max_alloc = 0; g_ram_avail = 0;
    calls = errors = reject = bytes = 0;
    queue_ready = 1;
}
static void run(void) {
    assert(join_queue(1, 1, 20*M, "first"));
    assert(join_queue(1, 20*M, 50*M, "second"));
    vka_mem_join_due();
}
static void adjacent(void) {
    // Neighbouring segments under map pressure: joined up to the cap, and never past what one allocation may be. A pair that cannot be joined does not idle the queue again
    setup(32*M, 300*M); g_maps_max = g_maps_n = 1; vka_mem_join_due(); assert(calls == 1 && bytes == 32*M && g_nsg == 2);
    vka_mem_join_due(); assert(calls == 1 && idles == 1);
    setup(32*M, 64*M); V.max_alloc = 40*M; vka_mem_join_due(); assert(calls == 1 && bytes == 32*M && g_nsg == 2);
    setup(32*M, 64*M); reject = 1; vka_mem_join_due(); assert(errors == 1 && !calls); vka_mem_join_due(); assert(errors == 1);
    atomic_fetch_add(&g_sg_gen, 1); vka_mem_join_due(); assert(errors == 2);
    // The renderer's own blocks (vka_mem_mapped) side by side: left alone, with no wait for the queue. A driver without placed maps has no way to join them
    setup(32*M, 64*M); g_sg[1].refs = g_sg[2].refs = 1 << 30; idles = 0; atomic_fetch_add(&g_sg_gen, 1); vka_mem_join_due(); assert(!calls && !idles && g_nsg == 3);
    g_maps_n = 0;
    // Joining the first two must keep exactly one reference to the shared tail.
    setup(32*M,64*M);
    uintptr_t tail[2] = {32*M};
    g_pool[g_npool++] = (pool_ent){.id=2,.lazy=1,.segs={tail,1,2}}; g_sg[2].refs = 2;
    assert(join_queue(1, 1, 20*M, "prefix"));
    vka_mem_join_due();
    assert(g_pool[0].segs.n == 2 && sl_has(&g_pool[0].segs,0) && sl_has(&g_pool[0].segs,32*M));
    assert(g_sg[1].refs == 2 && g_pool[1].segs.n == 1 && tail[0] == 32*M);
    assert(join_queue(1, 20*M, 50*M, "shared"));
    vka_mem_join_due();
    assert(g_sg[0].refs == 2 && g_pool[0].segs.n == 1 && g_pool[1].segs.n == 1 && tail[0] == 0);
    // An in-progress placement may have grown its list before it had to release the lock.
    setup(32*M,64*M);
    seglist placing = {0}, retiring = {0};
    sl_work a, b;
    sl_begin(&a, &placing); sl_begin(&b, &retiring);
    sl_add(&placing, 16*M); sl_add(&placing, 32*M); sl_add(&placing, 90*M);
    sl_add(&retiring, 16*M);
    g_sg[1].refs = 3; g_sg[2].refs = 2;
    assert(join_queue(1, 1, 20*M, "shared"));
    vka_mem_join_due();
    assert(g_sg[0].refs == 3 && placing.n == 3 && sl_has(&placing, 0) && !sl_has(&placing, 16*M));
    assert(retiring.n == 1 && retiring.lo[0] == 0);
    sl_end(&a); assert(g_sl_work == &b && !b.next);
    sl_end(&b); assert(!g_sl_work);
    free(placing.lo); free(retiring.lo);
    for (int alias = 0; alias <= 1; alias++) {
        setup(32*M, 0x47c6000);
        for (int i = 0; i < 3; i++) g_sg[i].fd_alias = alias;
        assert(join_queue(1, 0x300, 0x136d300, "first"));
        assert(join_queue(1, 0x136d300, 0x47c5a00, "second"));
        queue_ready = 0; vka_mem_join_due(); assert(!calls && g_njoin == 2);
        queue_ready = 1; vka_mem_join_due();
        assert(calls == 1 && bytes == 0x47c6000 && g_nsg == 1);
        assert(exported == alias);
        setup(48*M, 0xd5b6000);
        for (int i = 0; i < 3; i++) g_sg[i].fd_alias = alias;
        assert(join_queue(1, 0x2900, 0x2ec4900, "first"));
        assert(join_queue(1, 0x2ec4900, 0xd5b5380, "second"));
        vka_mem_join_due();
        assert(calls == 1 && bytes == 0xd5b6000 && g_nsg == 1);
        assert(exported == alias);
    }
    setup(32*M,64*M); V.max_alloc = 40*M; run();
    assert(calls == 1 && g_sg[0].hi == 32*M);
    setup(32*M,64*M); reject = 1; run();
    assert(errors == 1 && calls == 2 && bytes == 96*M && g_nsg == 1);
    setup(32*M,64*M); g_sg[2].refs = 2; run();
    assert(calls == 2 && g_nsg == 1);
    setup(32*M,64*M); g_sg[2].fd_alias = 1; run();
    assert(calls == 1 && g_nsg == 2);
    setup(32*M,64*M); g_sg[2].lo++;
    // Capturing a range can skip the hole, but must not join or place memory.
    uint64_t cursor = 32*M;
    assert(!vka_capture_run(&cursor, 32*M+1) && cursor == 32*M);
    assert(vka_capture_run(&cursor, 32*M+10) == 9 && cursor == 32*M+1);
    cursor = 64*M-3;
    assert(vka_capture_run(&cursor, 65*M) == 3 && cursor == 64*M-3);
    cursor = 64*M;
    assert(!vka_capture_run(&cursor, 65*M) && !calls && g_nsg == 3);
    run();
    assert(calls == 1 && g_nsg == 2);
    setup(32*M,64*M);
    assert(join_queue(1, 1, 20*M, "first"));
    assert(join_queue(2, 20*M, 50*M, "gone"));
    vka_mem_join_due();
    assert(calls == 1 && bytes == 32*M && !g_njoin);
}
static void capped(void) {
    set_number("DM_VK_PLACE_JOIN_MB", 40);
    setup(32*M,64*M); run();
    assert(calls == 1 && g_sg[0].hi == 32*M);
    setup(32*M,64*M); g_ram_avail = 2048*M; run();   // past the cap, with the RAM for it
    assert(calls == 1 && bytes == 64*M && g_nsg == 1);
}
static void tail(size_t mid, size_t n, size_t first, size_t split, size_t end) {
    const size_t page = getpagesize();
    n = (n+page-1)&~(page-1);
    char path[] = "join-XXXXXX";
    int fd = mkstemp(path); assert(fd >= 0); unlink(path);
    assert(ftruncate(fd,n)==0);
    uint8_t *map = mmap(NULL,n,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    uint8_t *guest = mmap(NULL,n,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
    assert(map != MAP_FAILED && guest != MAP_FAILED);
    uintptr_t base = (uintptr_t)guest;
    pool_ent *p = &g_pool[0]; *p = (pool_ent){.mem=base,.size=n,.part=1,.id=1,.pbytes=mid};
    g_nsg = g_njoin = retired = calls = 0;
    for (int i=0; i<2; i++) {
        seg_t s = {.lo=base+(i?16*M:0),.hi=base+(i?mid:16*M),.buf=BUF(i+1),.refs=1,.fd_alias=1};
        sg_insert(&s); sl_add(&p->segs,s.lo);
    }
    assert(join_queue(1,base+first,base+split,"prefix"));
#define PLAN() join_head(p,&p->segs,base+split,base+end,base+n)
    set_number("DM_VK_RAM_SAVER", 0); assert(!PLAN());
    set_number("DM_VK_RAM_SAVER", 1); assert(!PLAN());
    set_number("DM_VK_RAM_SAVER", 2);
    if (join_cap() < n) { assert(!PLAN()); close(fd); free(p->segs.lo); munmap(map,n); munmap(guest,n); return; }
    assert(PLAN()==mid);
    pending(base+mid); assert(!PLAN()); g_npend=0;
    g_sg[0].refs++; assert(!PLAN()); g_sg[0].refs--;
    g_sg[1].fd_alias=0; assert(!PLAN()); g_sg[1].fd_alias=1;
    V.fd_alias=0; assert(!PLAN()); V.fd_alias=1;
    V.max_alloc=n-1; assert(!PLAN()); V.max_alloc=0;
    g_join[0].id=2; assert(!PLAN()); g_join[0].id=1;
    assert(!join_head(p,&p->segs,base+split,base+end,base+n-page));
    assert(!join_head(p,&p->segs,base+split,base+mid,base+n));
    vka_fd_memory ex = {.fd=fd,.mapped=map};
    assert(alias_tail_ok(&ex,mid,n-mid));
    assert(mmap(guest+mid,n-mid,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_FIXED,fd,mid)==guest+mid);
    for (size_t k=0;k<n;k+=page) guest[k]=(uint8_t)(k/page*17+9);
    seg_t tail = {.lo=base+mid,.hi=base+n,.refs=1,.fd_alias=1,.buf=BUF(3),.mem=(VkDeviceMemory)4,
                  .head=mid,.join_fd=fd,.join_map=map,.bda=0x100000000ULL+mid};
    sg_insert(&tail); assert(!PLAN()); sl_add(&p->segs,tail.lo);
    g_placed_bytes=n+mid;
    VkBuffer b; VkDeviceSize o; VkDeviceAddress d;
    assert(vka_addr(base+mid+9,1,&b,&o,&d) && b==BUF(3) && o==mid+9 && d==0x100000000ULL+mid+9);
    assert(vka_addr_run(base+mid+9,n,&b,&o)==n-mid-9 && b==BUF(3) && o==mid+9);
    assert(!vka_addr(base+split,end-split,&b,&o,&d));
    reject_prot=1; assert(!join_alias(0,2));
    assert(!calls && !retired && g_nsg==3 && fcntl(fd,F_GETFD)!=-1);
    reject_prot=0;
    guest[mid-1]=33; map[mid+1]=99; guest[n-1]=73;
    copied=0; assert(join_alias(0,2)); assert(copied==mid);
    assert(!calls && retired==2 && g_nsg==1 && g_placed_bytes==n && p->segs.n==1);
    assert(fcntl(fd,F_GETFD)==-1 && errno==EBADF);
    assert(vka_addr(base+split,end-split,&b,&o,NULL) && b==BUF(3) && o==split);
    assert(guest[mid-1]==33 && guest[mid+1]==99 && guest[n-1]==73);
    for (size_t k=0;k<n;k+=page) assert(guest[k]==(uint8_t)(k/page*17+9));
    assert(!memcmp(map,guest,n));
    free(p->segs.lo); munmap(map,n); munmap(guest,n);
}
static void tails(void) {
    tail(32*M,0x47c6000,0x300,0x136d300,0x47c5a00);
    tail(48*M,0xd5b6000,0x2900,0x2ec4900,0xd5b5380);
    tail(32*M,0x62c6000,0x680,0x1f90680,0x62c5500);
}
