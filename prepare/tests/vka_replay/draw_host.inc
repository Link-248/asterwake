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
void vka_clear_outside(const vka_pclear *clear) { abort(); }
uint64_t nvn_new_serial(void) { abort(); }
VkImageView vka_tbuf_image_view(int id, uint8_t dim) { abort(); }
VkImageView vka_tbuf_image_view_format(int id, uint8_t dim, VkFormat *fmt) { abort(); }
VkBufferView vka_tbuf_view(int id, int storage) { abort(); }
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
int vka_grid_paint_context(char *buf, size_t size, int skip) { abort(); }
uint64_t vka_rp_gate_last(void) { return 0; }
void prefix_transfer_note(VkBuffer b, VkDeviceSize off, VkDeviceSize n, const char *site) { abort(); }
void prefix_update_drop(uint64_t dst, uint64_t n, uint64_t done, const char *site) { abort(); }
int vka_update_inline(VkCommandBuffer cb, uint64_t dst, uint64_t n, const void *data, int deferred) { abort(); }
int plat_mem_read(uint64_t addr, void *out, size_t len) { abort(); }
nvn_compute_tail nvn_prog_compute_tail(const prog_t *p) { abort(); }
const char *nvn_sparse_buffer_snapshot(uint64_t a, uint64_t *generation) { abort(); }
void vka_storage_pool(uint64_t a, char *out, size_t n) { abort(); }
uint64_t vka_buffer_run(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off, uint64_t *physical) { abort(); }
int vka_drv_c2(const vka_bstate *s, int st, int pool, int local, vka_c2_src *from, uint8_t *d) { abort(); }
void vka_drv_fill_stage(const vka_bstate *s, int st, int bank, int pool, uint8_t *d, int local) { abort(); }
size_t vka_drv_size(int st, int bank) { abort(); }
int vka_mem_chunks(uint64_t *lo, uint64_t *hi, uint64_t *bda, int max) { abort(); }
uint64_t vka_mem_gen(void) { abort(); }
uint64_t vka_mem_sink(void) { abort(); }
