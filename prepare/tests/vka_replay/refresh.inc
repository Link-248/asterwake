// Resolve pending null descriptors after a registration, pool or view change.
static uint8_t slot_memory[3][16], pool_state[3], registration_dirty[3];
static int updates, tries[3], fail_both, failed_view;
static vka_img slot_image[3];
static VkResult pool_view(VkDevice dev, const VkImageViewCreateInfo *ci,
                          const VkAllocationCallbacks *alloc, VkImageView *out) {
    uintptr_t id = (uintptr_t)ci->image;
    assert((id == 1 || id == 2) && ci->format == slot_image[id].f.view);
    if (fail_both) {
        assert(++tries[id] == 1);
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    if (failed_view && id == 1) {
        assert(failed_view++ == 1);
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    *out = (VkImageView)(id + 10);
    return VK_SUCCESS;
}
static void pool_update(VkDevice dev, uint32_t n, const VkWriteDescriptorSet *w,
                        uint32_t copies, const VkCopyDescriptorSet *unused) {
    assert(n == 1 && !copies && w->dstSet == g_set && !w->dstBinding);
    unsigned id = w->dstArrayElement;
    assert(id == 1 || id == 2);
    assert(w->pImageInfo->imageView == (VkImageView)(uintptr_t)(id + 10));
    assert(g_sv[0].e[id].v == w->pImageInfo->imageView);
    assert(!g_tdflag[id] && !(g_pfb_st[id] & PFB_NULL));
    updates++;
}
// A successful lookup records the alias even if making its view failed.
// The next notice of shared storage needs a fresh lookup. Exercise both
// the cached alias and its release before retrying the original registration.
static void release_alias(void) {
    uint64_t serial = g_treg[1].t.serial;
    smap_ent *se = map_get(serial);
    assert(se && se->im == &slot_image[1] && se->im->serial != serial);
    map_del(serial);
    vka_tex_drop(&slot_image[1]);
}
static void notify_slot(void) {
    // This registration starts on the null descriptor again.
    vkps_put(&g_sv[0], 1, g_null_view, 0, NULL);
    pool_state[1] |= PFB_NULL;
    null_pend_add(1);
    null_pend_note(slot_memory[1]);
    vka_tex_null_flush(vka_rp_cb());
}
static void pooled_views(const char *scenario) {
    treg_ent entries[3] = {0};
    g_treg = entries;
    g_ntreg = g_ntex_slots = 3;
    g_pfb_st = pool_state;
    g_tdflag = registration_dirty;
    g_set = (VkDescriptorSet)1;
    g_null_view = (VkImageView)1;
    g_vl_loaded = 1;
    vk.vkCreateImageView = pool_view;
    vk.vkUpdateDescriptorSets = pool_update;
    int alias = *scenario && *scenario != 'u' && *scenario != 'b';
    for (unsigned id = 1; id <= 2; id++) {
        vka_img *im = &slot_image[id];
        *im = linear_view(id, slot_memory[id], 8);
        im->serial = id + 6;
        im->gpu_owned = im->gpu_first = 1;
        im->wr_frame = frame;
        im->wr_prev = frame - 1;
        im->usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        assert(vka_fmt_of(im->d.format, &im->f));
        live_add(im);
        if (!alias) assert(vksm_put(&g_smap, im->serial, im));
        entries[id] = (treg_ent){.pgen = pool_generation, .t = {
            .mem = slot_memory[id], .pool = &test_pool, .serial = im->serial + 10 * alias, .L = im->L, .d = im->d,
        }};
    }
    vka_img *image = &slot_image[1];
    if (*scenario) {
        pool_state[1] = pool_state[2] = PFB_NULL;
        set_number("DM_VK_POOL_SHARE", 0); null_pend_add(1); assert(!g_nnp);
        set_number("DM_VK_POOL_SHARE", 1);
        if (*scenario == 'u') {
            image->gpu_owned = image->gpu_first = image->wr_frame = image->inited = 0;
            image->mode = ST_FILL;
            notify_slot(); assert(!updates);
            image->inited = 1; image->from_mem = 0; notify_slot(); assert(!updates);
            image->from_mem = 1; image->mode = ST_ZERO; notify_slot(); assert(!updates);
            image->mode = ST_FILL; notify_slot(); assert(!updates);
            image->mode = ST_TRACK; notify_slot(); assert(!updates);
            image->mode = ST_SPARSE; image->vretry = 1; notify_slot(); assert(!updates);
            image->vretry = 0; image->wr_frame = 1; notify_slot(); assert(!updates);
            image->wr_frame = 0; image->pdead = 1; notify_slot(); assert(!updates);
            image->pdead = 0; image->mem = slot_memory[2]; notify_slot(); assert(!updates);
            image->mem = slot_memory[1]; pool_generation = 2; notify_slot(); assert(!updates);
            pool_generation = 1; g_pool_last_read = 13; notify_slot(); assert(!updates && g_pool_retry);
            done = 13; vka_tex_null_flush(vka_rp_cb()); assert(updates == 1 && !g_nnp);
            image->vretry = 1; notify_slot(); assert(updates == 1 && g_nnp == 1);
            image->vretry = 0; notify_slot(); assert(updates == 2 && !g_nnp);
        } else if (*scenario == 'r') {
            reregister = image; notify_slot(); assert(!updates && (pool_state[1] & PFB_NULL));
            reregister = NULL; registration_dirty[1] = 0;
            release_alias();
            notify_slot(); assert(updates == 1 && !g_nnp);
        } else if (*scenario == 'b') {
            g_pool_refresh = fail_both = 1;
            null_pend_add(1); null_pend_add(2); null_pend_note(slot_memory[1]);
            vka_tex_null_flush(vka_rp_cb());
            assert(tries[1] == 1 && tries[2] == 1 && !updates && g_nnp == 2);
            fail_both = 0; null_pend_note(slot_memory[1]);
            vka_tex_null_flush(vka_rp_cb()); assert(updates == 2 && !g_nnp);
        } else if (*scenario == 'd') {
            for (int i = 0; i < NP_MAX; i++) null_pend_add(1);
            null_pend_add(2); null_pend_note(slot_memory[2]);
            assert(g_nnp == 2 && g_np_ready);
            vka_tex_null_flush(vka_rp_cb()); assert(!g_nnp && updates == 2);
            release_alias();
            notify_slot(); assert(!g_nnp && updates == 3);
        } else {
            failed_view = 1;
            null_pend_add(1); null_pend_add(2); null_pend_note(slot_memory[1]);
            vka_tex_null_flush(vka_rp_cb());
            assert(failed_view == 2 && updates == 1 && g_nnp == 1 && g_np[0] == 1);
            failed_view = 0;
            null_pend_note(slot_memory[1]);
            vka_tex_null_flush(vka_rp_cb());
            assert(g_nnp == 1 && updates == 1);
            release_alias();
            null_pend_note(slot_memory[1]);
            vka_tex_null_flush(vka_rp_cb()); assert(!g_nnp && updates == 2);
        }
        return;
    }
    notify_slot(); assert(!updates);   // default off
    g_pool_refresh = 1;
    done = 15; g_pool_last_read = 16;
    notify_slot(); assert(!updates && !g_ntd);   // no bypass through the dirty list
    g_pool_last_read = 19; done = 16;
    vka_tex_null_flush(vka_rp_cb()); assert(!updates);   // parked reader still counts
    done = 19;
    vka_tex_null_flush(vka_rp_cb()); assert(updates == 1 && !g_nnp);
    pool_generation = 2; notify_slot(); assert(updates == 1);
    pool_generation = 1; image->serial = 8; notify_slot(); assert(updates == 1);
    image->serial = 7; image->gpu_first = 0; notify_slot(); assert(updates == 1);
    image->gpu_first = 1; registration_dirty[1] = 1; notify_slot(); assert(updates == 1);
    registration_dirty[1] = 0; reregister = image; notify_slot(); assert(updates == 1 && (pool_state[1] & PFB_NULL));
    registration_dirty[1] = 0; reregister = NULL;
    free(image->views);
    image->views = NULL;
    failed_view = 1; notify_slot(); assert(updates == 1 && g_nnp == 1);
    failed_view = g_pool_refresh = 0;
    entries[1].t.serial += 10;
    notify_slot(); assert(updates == 2);
}
