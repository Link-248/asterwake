// No profiling, pending queries, transform feedback or texel buffers are
// active in these image-only draws.
int vka_pso_redrawn = 1;
void vka_crumb(VkCommandBuffer cb, int kind, uint64_t key) {}
void vka_gp_pass(const char *desc) {}
void vka_crash_mark(const char *kind, uint64_t pass, uint32_t draws, uint64_t shader, uint64_t pixel) {}
void vka_oq_pass_end(void) {}
void vka_rcg_pass_end(void) {}
void vka_rcg_results(void) {}
int vka_tf_geometry_active(void) { return 0; }
void vka_nan_pass(VkCommandBuffer cb, vka_img *const *im, const uint32_t *lv, const uint32_t *l0, int n) { abort(); }
void vka_part_split(void) { abort(); }
uint64_t nvn_new_serial(void) { abort(); }
VkImageView vka_tbuf_image_view(int id, uint8_t dim) { abort(); }
VkImageView vka_tbuf_image_view_format(int id, uint8_t dim, VkFormat *fmt) { abort(); }
VkBufferView vka_tbuf_view(int id, int storage, uint8_t dim) { abort(); }
int vka_tbuf_pool_stale(void) { abort(); }
void vka_tbuf_pool_refresh(VkCommandBuffer cb) { abort(); }
int vka_tbuf_pending(int id, uint8_t dim) { abort(); }
void vka_tbuf_refresh(int id, uint8_t dim, VkCommandBuffer cb) { abort(); }
_Atomic int vka_crash_active;
void mtl_stats(uint64_t *passes, uint64_t *draws) {
    if (passes) *passes = vka_n_rp;
    if (draws) *draws = 0;
}

vka_img *vka_pso_kept_im;
int vka_oq_counting(void) { return 0; }
uint64_t vka_rp_gate_last(void) { return 0; }
void prefix_transfer_note(VkBuffer b, VkDeviceSize off, VkDeviceSize n, const char *site) { abort(); }
void prefix_update_drop(uint64_t dst, uint64_t n, uint64_t done, const char *site) { abort(); }
int vka_update_inline(VkCommandBuffer cb, uint64_t dst, uint64_t n, const void *data, int deferred) { abort(); }
int plat_mem_read(uint64_t addr, void *out, size_t len) { abort(); }
nvn_compute_tail nvn_prog_compute_tail(const prog_t *p) { abort(); }
const char *nvn_sparse_buffer_snapshot(uint64_t a, uint64_t *generation) { abort(); }
void vka_storage_pool(uint64_t a, char *out, size_t n) { abort(); }
static int table_requests, table_builds;
static uint64_t table_gen;
int vka_mem_chunks(uint64_t *lo, uint64_t *hi, uint64_t *bda, int max) {
    assert(max > 0);
    table_builds++;
    lo[0] = table_gen ? table_gen * 4096 : 0xc000;
    hi[0] = lo[0] + 4096; bda[0] = lo[0] + 8192;
    return 1;
}
uint64_t vka_mem_gen(void) { table_requests++; return table_gen ? table_gen : table_requests; }
uintptr_t raw_map(uint64_t gen, int new_submission, int *built) {
    int before = table_builds;
    VkDescriptorBufferInfo b;
    table_gen = gen;
    if (new_submission) g_gm.valid = 0;
    assert(gmem_map(&b));
    uint64_t row;
    memcpy(&row, g_gm.s.ptr + DMSH_GMEM_MAP_ENTRY, sizeof row);
    assert(row == gen * 4096);
    *built = before != table_builds;
    return (uintptr_t)b.buffer;
}
uint64_t vka_mem_sink(void) { return 0; }

void bind_raw(int first, int fail) {
    static vka_dstate state;
    dmsh_vk_entry e = {0};
    vka_shader shader = {.e=&e};
    vka_res r[2] = {{.what=VKA_R_GMEM_MAP, .desc=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER},
                    {.what=VKA_R_GMEM_LOG, .desc=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .binding=1}};
    int log = first == VKA_R_GMEM_LOG ? 0 : 1;
    if (!log) { vka_res t = r[0]; r[0] = r[1]; r[1] = t; }
    g_drv_memo = 0; g_w.n = 0; table_requests = 0;
    assert(stage_write_descriptors(&state, 1, &shader, r, 2, 0, NULL, 0, 0));
    assert(table_requests == 1 && g_w.n == 2);
    if (fail) assert(!g_w.bi[0].buffer && !g_w.bi[1].buffer);
    else {
        assert(g_w.bi[1-log].buffer == g_gm.s.buf && g_w.bi[log].range == VKA_GML_BYTES);
        ((uint32_t *)g_w.bi[log].buffer)[0] = 1u << 1;
    }
}
int vka_tbuf_pool_id(int k) { abort(); }
void vka_tbuf_pool_read(int id) { abort(); }
int vka_wait_done(uint64_t f, uint64_t timeout_ns) { abort(); }
