// Scratch blocks retire on either the graphics or the upload timeline.
#define MB (1ull << 20)
#define CB(i) ((VkCommandBuffer)(uintptr_t)(i))
static int loading, flushed, fail_begin, fail_submit, last_size;
static int released[16];
static void unmap_block(VkDevice d, VkDeviceMemory m) {}
static void destroy_block(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) {
    unsigned i = (uintptr_t)b;
    assert(i < 16 && !released[i]++);
}
static void free_block(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) {}
static VkResult reset_batch(VkCommandBuffer cb, VkCommandBufferResetFlags flags) { return VK_SUCCESS; }
static VkResult begin_batch(VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi) {
    if (!fail_begin) return VK_SUCCESS;
    fail_begin = 0; return VK_ERROR_OUT_OF_HOST_MEMORY;
}
static VkResult end_batch(VkCommandBuffer cb) { return VK_SUCCESS; }
static VkResult flush_batch(VkQueue q, uint32_t n, const VkSubmitInfo *i, VkFence f) {
    flushed++;
    return fail_submit ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS;
}
void vka_barrier_at(VkCommandBuffer cb, const char *file, int line) {}
void vka_xp_ts(VkCommandBuffer cb, int site) {}
int vka_load_staging(void) { return loading; }
VkCommandBuffer vka_rp_cb(void) { return CB(32); }
static int timeout_on_query, query_error;
static VkResult counter(VkDevice dev, VkSemaphore sem, uint64_t *value) {
    if (timeout_on_query) vka_hang_declared = 1;
    *value = query_error ? UINT64_MAX : 3;
    return query_error;
}
static uint64_t waited; static int wait_error;
static VkResult wait_upload(VkDevice dev, const VkSemaphoreWaitInfo *wi, uint64_t timeout) {
    assert(!vka_hang_declared && *wi->pValues > waited);   // never wait twice for the same completed batch
    if (wait_error) return wait_error;
    waited = *wi->pValues;
    return VK_SUCCESS;
}
static int attempts;
static VkResult allocation_error;
static VkResult allocate(VkDevice dev, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *allocator, VkDeviceMemory *mem) {
    return ++attempts == 1 ? allocation_error : VK_SUCCESS;
}
static VkResult create_block(VkDevice d, const VkBufferCreateInfo *bi, const VkAllocationCallbacks *a, VkBuffer *b) {
    last_size = bi->size;
    return allocation_error;
}
static void allocation_pressure(void) {
    // Graphics and upload fences are independent. Retain an upload still in use.
    sblk *uploading = calloc(1, sizeof *uploading), *done = calloc(1, sizeof *done);
    *uploading = (sblk){.up=1, .size=16*MB, .fence=4};
    *done = (sblk){.buf=(VkBuffer)1, .next=uploading, .size=16*MB, .fence=7};
    g_busy = done; g_utl = (VkSemaphore)1; g_scratch_bytes = 32*MB;
    allocation_error = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    assert(sblk_allocate(NULL, NULL, 0) == allocation_error && attempts == 1 && !released[1]);
    attempts = 0; allocation_error = VK_ERROR_DEVICE_LOST;
    assert(sblk_allocate(NULL, NULL, 1) == allocation_error && attempts == 1 && !released[1]);
    attempts = 0; allocation_error = VK_ERROR_OUT_OF_HOST_MEMORY; timeout_on_query = 1;
    assert(sblk_allocate(NULL, NULL, 1) == allocation_error && attempts == 1 && !released[1] && vka_hang_declared);
    vka_hang_declared = timeout_on_query = attempts = 0;
    assert(!sblk_allocate(NULL, NULL, 1) && attempts == 2 && released[1] && g_busy == uploading);
    attempts = 0; allocation_error = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    assert(sblk_allocate(NULL, NULL, 1) == allocation_error && attempts == 1 && !released[0]);
    attempts = 0; uploading->fence = 3;
    assert(!sblk_allocate(NULL, NULL, 1) && attempts == 2 && !g_busy && !g_scratch_bytes);
}
static void first_block(int saver, int enabled, int upload, VkDeviceSize expected) {
    uint8_t byte;
    sblk idle = {.size=expected, .fence=7, .ptr=&byte};
    g_busy = &idle; g_scratch_bytes = idle.size;
    set_number("DM_VK_SCRATCH_SMALL", enabled); set_number("DM_VK_RAM_SAVER", saver); vka_scr_up = upload;
    vka_span span;
    assert(vka_scratch(MB, 16, &span) && g_open[upload] == &idle && !g_busy);
    assert(idle.used == MB && g_ubytes == upload * MB);
    g_open[upload] = NULL; g_scratch_bytes = g_ubytes = 0;
    set_number("DM_VK_SCRATCH_SMALL", 1); set_number("DM_VK_RAM_SAVER", 2); vka_scr_up = 0;
}
static void full_blocks(int upload, int indices) {
    uint8_t data[64], byte;
    sblk tail = {.size=4*MB, .buf=(VkBuffer)1, .ptr=data, .up=upload, .indices=indices};
    sblk spare = {.size=16*MB, .buf=(VkBuffer)4, .ptr=&byte, .indices=1, .fence=7};
    sblk whole = {.size=16*MB, .buf=(VkBuffer)3, .ptr=&byte, .next=&spare, .fence=7};
    sblk large = {.size=32*MB, .buf=(VkBuffer)2, .ptr=&byte, .next=&whole, .fence=7};
    g_open[upload] = &tail; g_busy = &large; g_scratch_bytes = 68*MB;
    vka_scr_up = upload;
    vka_span s;
    assert(vka_scratch(3, 1, &s) && s.buf == (VkBuffer)1 && !s.off);
    assert(vka_scratch(32*MB, 16, &s) && s.buf == (VkBuffer)2 && !s.off);
    assert(vka_scratch(16*MB, 16, &s) && s.buf == (VkBuffer)3 && !s.off);
    assert(upload ? vka_scratch(12, 16, &s) : vka_scratch_indices(12, 16, &s));
    if (upload || indices) {
        assert(s.buf == (VkBuffer)1 && s.off == 16 && s.ptr == data + 16 && tail.used == 28);
        assert(g_busy == &spare);
    } else assert(s.buf == (VkBuffer)4 && !s.off && !g_busy);   // the tail cannot serve indices
    assert(g_ubytes == (upload ? 48*MB + 15 : 0));
    retire(upload, 9);
    assert(!g_open[upload] && !g_ubytes && tail.fence == 9 && whole.fence == 9 && large.fence == 9);
    assert(large.up == upload && whole.up == upload && !sblk_idle(&whole, 7, 3));
    g_busy = NULL; vka_scr_up = 0; g_scratch_bytes = 0; g_hwm = (vkhw){0};
}
static void small_pressure(void) {
    uint8_t byte;
    sblk ready = {.buf=(VkBuffer)7, .ptr=&byte, .size=16*MB, .indices=1};
    g_ready = &ready; g_nready = 1; g_ready_bytes = g_scratch_bytes = ready.size;
    vka_span span;
    allocation_error = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    assert(!vka_scratch(20*MB, 16, &span) && g_ready == &ready);   // too large
    allocation_error = VK_ERROR_DEVICE_LOST;
    assert(!vka_scratch(64, 16, &span) && g_ready == &ready && last_size == 4*MB && vka_hang_declared);
    vka_hang_declared = 0;
    allocation_error = VK_ERROR_OUT_OF_HOST_MEMORY;
    assert(vka_scratch_indices(64, 16, &span) && last_size == 4*MB);
    assert(span.ptr == &byte && span.buf == (VkBuffer)7 && g_open[0] == &ready && !g_ready && !g_nready);
    assert(!g_ready_bytes && g_scratch_bytes == ready.size && g_scr_ready == 1 && !g_scr_made);
    g_open[0] = NULL; g_scratch_bytes = 0;
}
static void scratch(void) {
    now = 10000000000ull; g_done = 7;
    vk.vkGetSemaphoreCounterValue = counter;
    vk.vkWaitSemaphores = wait_upload;
    vk.vkAllocateMemory = allocate;
    vk.vkCreateBuffer = create_block;
    vk.vkUnmapMemory = unmap_block;
    vk.vkDestroyBuffer = destroy_block;
    vk.vkFreeMemory = free_block;
    vk.vkResetCommandBuffer = reset_batch;
    vk.vkBeginCommandBuffer = begin_batch;
    vk.vkEndCommandBuffer = end_batch;
    vk.vkQueueSubmit = flush_batch;
    set_number("DM_VK_RAM_SAVER", 2);
    allocation_pressure();
    for (int upload = 0; upload <= 1; ++upload) {
        full_blocks(upload, 0);
        full_blocks(upload, 1);
        first_block(0, 1, upload, 16*MB);
        first_block(1, 1, upload, 4*MB);
        first_block(2, 1, upload, 4*MB);
        first_block(1, 0, upload, 16*MB);
    }
    small_pressure();
    g_upool = (VkCommandPool)1;
    for (int i = 0; i < NUP; ++i) g_ub[i].cb = CB(i+1);
    assert(vka_up_begin() == CB(1));
    g_ubytes = 16*MB;
    assert(vka_up_point(CB(1)) == CB(1) && !flushed);
    assert(vka_up_next(CB(1), 2*MB) == CB(1) && !flushed);   // ordinary 64 MiB threshold
    loading = 1; set_number("DM_VK_UPLOAD_BATCH_MB", 64);
    assert(vka_up_point(CB(1)) == CB(1) && !flushed);
    g_ubytes = 14*MB; set_number("DM_VK_UPLOAD_BATCH_MB", 16);
    assert(vka_up_next(CB(1), 3*MB) == CB(1) && !flushed);   // explicit threshold is not projected
    unsetenv("DM_VK_UPLOAD_BATCH_MB"); vka_env_gen++;
    assert(vka_up_next(CB(1), 2*MB) == CB(1) && !flushed);   // the next run fits exactly
    assert(vka_up_next(CB(1), 3*MB) == CB(2) && flushed == 1);
    g_ubytes = 16*MB;
    assert(vka_up_cur(CB(1)) == CB(2));   // the original batch was sent
    fail_begin = 1;
    VkCommandBuffer last_copy = vka_up_point(CB(2));
    assert(last_copy == vka_rp_cb() && !vka_scr_up && flushed == 2);
    assert(vka_up_point(last_copy) == last_copy);
    // The final barrier must follow the last mip's copy, even if a batch could start again now.
    assert(vka_up_cur(CB(1)) == last_copy && !vka_scr_up && g_ui < 0);
    // A nested upload can leave a batch open without moving the outer copy off replay.
    assert(vka_up_begin() == CB(4));
    vka_up_end();
    assert(g_ui >= 0 && vka_up_cur(CB(1)) == last_copy && !vka_scr_up);
    vka_up_end();
    assert(vka_up_begin() == CB(4) && vka_up_cur(CB(4)) == CB(4) && vka_scr_up);
    g_ubytes = 16*MB; fail_submit = 1;
    assert(!vka_up_next(CB(4), MB) && flushed == 3 && g_ui < 0);
    fail_submit = 0;
    assert(vka_up_begin() == CB(5));
    g_ubytes = 16*MB; vka_hang_declared = fail_begin = 1;
    assert(!vka_up_point(CB(5)) && !vka_up_cur(CB(5)));
    vka_hang_declared = fail_begin = 0;
    vka_up_end();
    g_ubytes = 0;
    query_error = 1; assert(up_done() == 0); query_error = 0;
    memset(released, 0, sizeof released);
    sblk *b[16];
    for (int i = 0; i < 16; i++) {
        b[i] = calloc(1, sizeof *b[i]); b[i]->buf = (VkBuffer)(uintptr_t)i;
        b[i]->size = i < 13 ? 4*MB : 16*MB;
        g_scratch_bytes += b[i]->size;
        if (i < 14) { b[i]->fence = 7; b[i]->next = g_busy; g_busy = b[i]; }
        else { b[i]->next = g_ready; g_ready = b[i]; g_ready_bytes += b[i]->size; }
    }
    b[13]->up = 1; b[13]->fence = 3;   // retired upload
    b[12]->up = 1; b[12]->fence = 4;   // still in flight even though done is 7
    vka_scratch_pressure(1, 0); retire(0, 8); assert(g_scratch_bytes == 100*MB);
    set_number("DM_VK_SCRATCH_QUIET_MB", -1); vka_scratch_pressure(1, 100); retire(0, 8); assert(g_scratch_bytes == 100*MB);
    unsetenv("DM_VK_SCRATCH_QUIET_MB"); vka_env_gen++; set_number("DM_VK_SCRATCH_IDLE_MB", 32); vka_scratch_pressure(1, 200); retire(0, 8); assert(g_scratch_bytes == 100*MB);
    set_number("DM_VK_SCRATCH_IDLE_MB", -1); set_number("DM_VK_RAM_SAVER", 1); vka_scratch_pressure(1, 300); retire(0, 8); assert(g_scratch_bytes == 100*MB);
    set_number("DM_VK_RAM_SAVER", 2); timeout_on_query = 1; vka_scratch_pressure(1, 350); retire(0, 8);
    assert(vka_hang_declared && g_scratch_bytes == 100*MB && !released[12]);
    vka_hang_declared = timeout_on_query = 0;
    set_number("DM_VK_RAM_SAVER", 2); vka_scratch_pressure(1, 400); retire(0, 8);
    assert(g_scratch_bytes == 44*MB && released[13] && !released[12] && g_ready_bytes == 32*MB);
    sblk open = {.size=4*MB}, upload = {.size=4*MB};
    g_open[0] = &open; g_open[1] = &upload; g_scratch_bytes += 8*MB;
    set_number("DM_VK_SCRATCH_QUIET_MB", 0); vka_scratch_pressure(1, 400); retire(0, 8);
    assert(g_scratch_bytes == 52*MB);   // do not churn within the same quiet interval
    vka_scratch_pressure(1, 500); retire(0, 9);
    assert(g_scratch_bytes == 44*MB && open.size && upload.size && !released[12] && g_ready == b[15]);

    // A failed counter read cannot undo a successful wait or authorize a free.
    sblk first = {.size=32*MB, .up=1, .fence=5}, second = {.size=32*MB, .up=1, .fence=6, .next=&first};
    first.next = g_busy; g_busy = &second; g_scratch_bytes += 64*MB; query_error = -1;
    vka_up_throttle(); assert(waited == 5 && g_n_uwait == 2 && !vka_hang_declared);   // batches 4 and 5
    vka_up_throttle(); assert(waited == 5 && g_n_uwait == 2 && !vka_hang_declared);   // next miss, same completed batches
    assert(up_wait(4) && g_n_uwait == 2);   // a slot comes round again
    wait_error = VK_TIMEOUT;
    assert(!up_wait(6) && !up_wait(6) && waited == 5 && g_n_uwait == 4);   // neither wait proves completion
    wait_error = 0;
    // Device loss on the upload query also bars freeing ordinary staging.
    first.up = 0; query_error = VK_ERROR_DEVICE_LOST;
    vka_scratch_pressure(1, 600); retire(0, 10);
    assert(vka_hang_declared && first.size && second.size && g_scratch_bytes == 108*MB);
    vka_hang_declared = 0;
    assert(up_wait(6) && vka_hang_declared && waited == 5);
    for (int i = 0; i < 16; ++i) if (!released[i]) free(b[i]);
}
uint64_t vka_mem_placed_nolock(void) { return 0; }
uint64_t vks_bytes_nolock(void) { return 0; }
uint64_t vka_imem_zbytes_nolock(void) { return 0; }
void vka_tex_uploads_wait(void) {}
