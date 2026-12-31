// No pending dispatch, device hang, profiling or tracing during replay.
_Atomic int vka_hang_declared;
_Atomic(VkCommandBuffer) vka_disp_pend;
uint64_t vka_disp_cleared;
int vka_gp_active;
void vka_enc_sync(void) {}
void vka_gp_mark(VkCommandBuffer cb, const char *file, int line) {}
void vka_qtrace(int kind, uint64_t q, uint64_t fence, uint64_t x, uint32_t a, uint32_t b, uint32_t c, uint32_t d, const volatile void *w) {}
VkCommandBuffer vka_rp_cb(void) { return (VkCommandBuffer)(uintptr_t)1; }
static void format_properties(VkPhysicalDevice pd, VkFormat format, VkFormatProperties *out) {
    *out = (VkFormatProperties){.optimalTilingFeatures=VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT};
    if (format == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32)
        out->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    // paint.inc uses both views of its RG8 target as colour attachments.
    if (format == VK_FORMAT_R8G8_UNORM || format == VK_FORMAT_R8G8_UINT)
        out->optimalTilingFeatures |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
}
