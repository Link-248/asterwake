// Included by vka_dev.c. What Mesa's Zink uses of a driver beyond the extensions the renderer enables, for a game that draws with OpenGL only (vka_guestgl.c): each one the driver has is enabled with
// every feature the driver reports for it, as Zink would on a device of its own. Mesa decides from the extension list which of them it uses
typedef struct { const char *name; VkStructureType type; uint32_t size; } glx_t;
static const glx_t GLX[] = {
#ifdef VK_KHR_maintenance5
    {"VK_KHR_maintenance5", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR, sizeof(VkPhysicalDeviceMaintenance5FeaturesKHR)},
#endif
#ifdef VK_KHR_maintenance6
    {"VK_KHR_maintenance6", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_6_FEATURES_KHR, sizeof(VkPhysicalDeviceMaintenance6FeaturesKHR)},
#endif
#ifdef VK_KHR_maintenance7
    {"VK_KHR_maintenance7", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_7_FEATURES_KHR, sizeof(VkPhysicalDeviceMaintenance7FeaturesKHR)},
#endif
#ifdef VK_KHR_maintenance8
    {"VK_KHR_maintenance8", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_8_FEATURES_KHR, sizeof(VkPhysicalDeviceMaintenance8FeaturesKHR)},
#endif
#ifdef VK_KHR_maintenance9
    {"VK_KHR_maintenance9", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_9_FEATURES_KHR, sizeof(VkPhysicalDeviceMaintenance9FeaturesKHR)},
#endif
#ifdef VK_EXT_depth_clip_control
    {"VK_EXT_depth_clip_control", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT, sizeof(VkPhysicalDeviceDepthClipControlFeaturesEXT)},
#endif
#ifdef VK_EXT_depth_clip_enable
    {"VK_EXT_depth_clip_enable", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT, sizeof(VkPhysicalDeviceDepthClipEnableFeaturesEXT)},
#endif
#ifdef VK_EXT_depth_clamp_zero_one
    {"VK_EXT_depth_clamp_zero_one", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLAMP_ZERO_ONE_FEATURES_EXT, sizeof(VkPhysicalDeviceDepthClampZeroOneFeaturesEXT)},
#endif
#ifdef VK_EXT_legacy_vertex_attributes
    {"VK_EXT_legacy_vertex_attributes", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LEGACY_VERTEX_ATTRIBUTES_FEATURES_EXT, sizeof(VkPhysicalDeviceLegacyVertexAttributesFeaturesEXT)},
#endif
#ifdef VK_EXT_shader_atomic_float
    {"VK_EXT_shader_atomic_float", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT, sizeof(VkPhysicalDeviceShaderAtomicFloatFeaturesEXT)},
#endif
#ifdef VK_EXT_pipeline_robustness
    {"VK_EXT_pipeline_robustness", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_ROBUSTNESS_FEATURES_EXT, sizeof(VkPhysicalDevicePipelineRobustnessFeaturesEXT)},
#endif
#ifdef VK_EXT_dynamic_rendering_unused_attachments
    {"VK_EXT_dynamic_rendering_unused_attachments", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_FEATURES_EXT, sizeof(VkPhysicalDeviceDynamicRenderingUnusedAttachmentsFeaturesEXT)},
#endif
#ifdef VK_EXT_attachment_feedback_loop_layout
    {"VK_EXT_attachment_feedback_loop_layout", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_FEATURES_EXT, sizeof(VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT)},
#endif
#ifdef VK_EXT_attachment_feedback_loop_dynamic_state
    {"VK_EXT_attachment_feedback_loop_dynamic_state", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_FEATURES_EXT, sizeof(VkPhysicalDeviceAttachmentFeedbackLoopDynamicStateFeaturesEXT)},
#endif
#ifdef VK_EXT_fragment_shader_interlock
    {"VK_EXT_fragment_shader_interlock", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT, sizeof(VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT)},
#endif
#ifdef VK_EXT_descriptor_buffer
    {"VK_EXT_descriptor_buffer", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT, sizeof(VkPhysicalDeviceDescriptorBufferFeaturesEXT)},
#endif
#ifdef VK_EXT_transform_feedback
    {"VK_EXT_transform_feedback", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT, sizeof(VkPhysicalDeviceTransformFeedbackFeaturesEXT)},
#endif
#ifdef VK_KHR_dynamic_rendering_local_read
    {"VK_KHR_dynamic_rendering_local_read", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR, sizeof(VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR)},
#endif
#ifdef VK_EXT_multisampled_render_to_single_sampled
    {"VK_EXT_multisampled_render_to_single_sampled", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_FEATURES_EXT, sizeof(VkPhysicalDeviceMultisampledRenderToSingleSampledFeaturesEXT)},
#endif
#ifdef VK_KHR_shader_clock
    {"VK_KHR_shader_clock", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_CLOCK_FEATURES_KHR, sizeof(VkPhysicalDeviceShaderClockFeaturesKHR)},
#endif
#ifdef VK_EXT_non_seamless_cube_map
    {"VK_EXT_non_seamless_cube_map", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_NON_SEAMLESS_CUBE_MAP_FEATURES_EXT, sizeof(VkPhysicalDeviceNonSeamlessCubeMapFeaturesEXT)},
#endif
#ifdef VK_EXT_border_color_swizzle
    {"VK_EXT_border_color_swizzle", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BORDER_COLOR_SWIZZLE_FEATURES_EXT, sizeof(VkPhysicalDeviceBorderColorSwizzleFeaturesEXT)},
#endif
#ifdef VK_EXT_extended_dynamic_state3
    {"VK_EXT_extended_dynamic_state3", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT, sizeof(VkPhysicalDeviceExtendedDynamicState3FeaturesEXT)},
#endif
#ifdef VK_EXT_color_write_enable
    {"VK_EXT_color_write_enable", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COLOR_WRITE_ENABLE_FEATURES_EXT, sizeof(VkPhysicalDeviceColorWriteEnableFeaturesEXT)},
#endif
#ifdef VK_EXT_extended_dynamic_state2
    {"VK_EXT_extended_dynamic_state2", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT, sizeof(VkPhysicalDeviceExtendedDynamicState2FeaturesEXT)},
#endif
#ifdef VK_EXT_rasterization_order_attachment_access
    {"VK_EXT_rasterization_order_attachment_access", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT, sizeof(VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT)},
#endif
#ifdef VK_EXT_multi_draw
    {"VK_EXT_multi_draw", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_FEATURES_EXT, sizeof(VkPhysicalDeviceMultiDrawFeaturesEXT)},
#endif
#ifdef VK_EXT_primitives_generated_query
    {"VK_EXT_primitives_generated_query", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVES_GENERATED_QUERY_FEATURES_EXT, sizeof(VkPhysicalDevicePrimitivesGeneratedQueryFeaturesEXT)},
#endif
#ifdef VK_EXT_line_rasterization
    {"VK_EXT_line_rasterization", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT, sizeof(VkPhysicalDeviceLineRasterizationFeaturesEXT)},
#endif
#ifdef VK_EXT_primitive_topology_list_restart
    {"VK_EXT_primitive_topology_list_restart", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVE_TOPOLOGY_LIST_RESTART_FEATURES_EXT, sizeof(VkPhysicalDevicePrimitiveTopologyListRestartFeaturesEXT)},
#endif
#ifdef VK_KHR_workgroup_memory_explicit_layout
    {"VK_KHR_workgroup_memory_explicit_layout", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_WORKGROUP_MEMORY_EXPLICIT_LAYOUT_FEATURES_KHR, sizeof(VkPhysicalDeviceWorkgroupMemoryExplicitLayoutFeaturesKHR)},
#endif
#ifdef VK_EXT_memory_priority
    {"VK_EXT_memory_priority", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT, sizeof(VkPhysicalDeviceMemoryPriorityFeaturesEXT)},
#endif
#ifdef VK_KHR_shader_float_controls2
    {"VK_KHR_shader_float_controls2", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT_CONTROLS_2_FEATURES_KHR, sizeof(VkPhysicalDeviceShaderFloatControls2FeaturesKHR)},
#endif
#ifdef VK_KHR_shader_subgroup_rotate
    {"VK_KHR_shader_subgroup_rotate", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_ROTATE_FEATURES_KHR, sizeof(VkPhysicalDeviceShaderSubgroupRotateFeaturesKHR)},
#endif
#ifdef VK_EXT_provoking_vertex
    {"VK_EXT_provoking_vertex", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT, sizeof(VkPhysicalDeviceProvokingVertexFeaturesEXT)},   // without it Mesa puts a geometry shader into every draw, for OpenGL's last vertex rule
#endif
#ifdef VK_EXT_extended_dynamic_state
    {"VK_EXT_extended_dynamic_state", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT, sizeof(VkPhysicalDeviceExtendedDynamicStateFeaturesEXT)},
#endif
#ifdef VK_EXT_4444_formats
    {"VK_EXT_4444_formats", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_4444_FORMATS_FEATURES_EXT, sizeof(VkPhysicalDevice4444FormatsFeaturesEXT)},
#endif
#ifdef VK_KHR_unified_image_layouts
    {"VK_KHR_unified_image_layouts", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR, sizeof(VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR)},
#endif
#ifdef VK_KHR_shader_fma
    {"VK_KHR_shader_fma", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FMA_FEATURES_KHR, sizeof(VkPhysicalDeviceShaderFmaFeaturesKHR)},
#endif
    // No features of their own, or an older name of an extension the renderer enables with them
    {"VK_EXT_robustness2", 0, 0}, {"VK_EXT_index_type_uint8", 0, 0}, {"VK_EXT_vertex_attribute_divisor", 0, 0}, {"VK_EXT_calibrated_timestamps", 0, 0},
    {"VK_EXT_shader_stencil_export", 0, 0}, {"VK_EXT_blend_operation_advanced", 0, 0}, {"VK_EXT_sample_locations", 0, 0}, {"VK_EXT_post_depth_coverage", 0, 0}, {"VK_EXT_shader_viewport_index_layer", 0, 0},
    {"VK_EXT_load_store_op_none", 0, 0}, {"VK_EXT_external_memory_host", 0, 0}, {"VK_KHR_swapchain_mutable_format", 0, 0}, {"VK_EXT_shader_subgroup_ballot", 0, 0}, {"VK_EXT_shader_subgroup_vote", 0, 0},
    {"VK_EXT_sampler_filter_minmax", 0, 0}, {"VK_KHR_sampler_mirror_clamp_to_edge", 0, 0}, {"VK_KHR_draw_indirect_count", 0, 0}};
static uint32_t gl_exts(VkPhysicalDeviceFeatures2 *f2, const char **dext, uint32_t n) {
    uint32_t have = 0; vk.vkEnumerateDeviceExtensionProperties(V.pd, NULL, &have, NULL); VkExtensionProperties *e = calloc(have ? have : 1, sizeof *e);
    if (!e) return n;
    vk.vkEnumerateDeviceExtensionProperties(V.pd, NULL, &have, e);
    VkBaseOutStructure *last = (VkBaseOutStructure *)f2; while (last->pNext) last = last->pNext;
    for (size_t i = 0; i < sizeof GLX / sizeof *GLX && n < VKA_MAX_DEXT; i++) {
        uint32_t k = 0; while (k < n && strcmp(dext[k], GLX[i].name)) k++;
        if (k == n) { if (!has_ext(e, have, GLX[i].name)) continue; dext[n++] = GLX[i].name; }
        int linked = !GLX[i].size; for (VkBaseOutStructure *x = (VkBaseOutStructure *)f2; x && !linked; x = x->pNext) linked = x->sType == GLX[i].type;
        VkBaseOutStructure *s = linked ? NULL : calloc(1, GLX[i].size); if (!s) continue;   // (kept: the device's create info is used again, vka_hold_device)
        s->sType = GLX[i].type; last->pNext = s; last = s;
    }
    free(e); vk.vkGetPhysicalDeviceFeatures2(V.pd, f2);   // all of them on, also the few the renderer leaves off for itself
    return n;
}
