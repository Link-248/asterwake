static vka_img images[DLSS_TEXTURES];
vka_img *vka_tex_get(const tex_t *t, VkCommandBuffer cb) { return &images[t->serial]; }
void vka_tex_own(vka_img *im, VkCommandBuffer cb) {}
void vka_img_read(vka_img *im) { assert(im); }
void vka_img_written_at(vka_img *im, const char *file, int line, int kind, const vka_sub *w) { assert(im == &images[DLSS_OUTPUT]); }
void vka_barrier_at(VkCommandBuffer cb, const char *file, int line) {}
VkImageView vka_view(vka_img *im, VkFormat fmt, VkImageViewType type, VkImageAspectFlags aspect, uint32_t level,
                     uint32_t nlevels, uint32_t layer, uint32_t nlayers, const VkComponentMapping *swz) { return (VkImageView)1; }
