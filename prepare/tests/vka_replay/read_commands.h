static VkResult reset_read(VkCommandBuffer cb, VkCommandBufferResetFlags flags) {
    assert(cb == g_rtcb && !flags);
    return VK_SUCCESS;
}
static VkResult reset_fences(VkDevice dev, uint32_t n, const VkFence *f) {
    assert(n == 1 && *f == g_rtfe);
    return VK_SUCCESS;
}
static VkResult begin_read(VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi) {
    assert(cb == g_rtcb && bi->flags == VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
    return VK_SUCCESS;
}
static VkResult end_read(VkCommandBuffer cb) { assert(cb == g_rtcb); return VK_SUCCESS; }
static VkResult submit_read(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) {
    assert(n == 1 && f == g_rtfe && s->commandBufferCount == 1 && *s->pCommandBuffers == g_rtcb);
    return VK_SUCCESS;
}
static VkResult wait_read(VkDevice dev, uint32_t n, const VkFence *f, VkBool32 all, uint64_t timeout) {
    assert(all && timeout == vka_hang_ns());
    return reset_fences(dev, n, f);
}
