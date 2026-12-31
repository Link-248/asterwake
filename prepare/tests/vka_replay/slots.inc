static void placed_update(void) {
    done = 11;
    fence = 12;
    static _Alignas(4096) uint8_t mem[0x34600], expected[sizeof mem];
    uint8_t update[4] = {4,3,2,1};
    memset(mem, 0x5a, sizeof mem);
    memcpy(expected, mem, sizeof mem);
    memcpy(expected + 0x10008, update, sizeof update);
    guest_base = (uintptr_t)mem;
    gw_t w[] = {{guest_base + 0x10008, guest_base + 0x1000c, 0, 7, 0, GW_UPDATE, 0, update}};
    g_gw = w; g_ngw = 1; g_gwseq = 8;
    uint64_t seen;
    // Whole placed range, mixed regular and placed pages, then regular RAM.
    uintptr_t starts[] = {guest_base, guest_base + 4096, guest_base + sizeof mem};
    for (unsigned i = 0; i < 3; i++) {
        placed = starts[i];
        reads = 0;
        uint8_t *c = gw_content(mem, sizeof mem, &seen);
        assert(c && seen == 7 && !memcmp(c, expected, sizeof mem));
        assert(reads == (i != 0));
        free(c);
    }
    // No reservation, expired reservation, or unmapped pages. Never dereference
    // the inaccessible address or acknowledge the incomplete snapshot.
    guest_base = placed = 0x40000;
    w->lo = guest_base + 4; w->hi = guest_base + 8;
    for (int i = 0; i < 3; i++) {
        fence = i ? 10 + i : 0;
        unmapped = i == 2;
        uint8_t *c = gw_content((void *)guest_base, 16, &seen);
        assert(c && !c[0] && !memcmp(c + 4, update, 4) && !c[15] && seen == 6);
        free(c);
    }
    // A full overwrite needs no prior bytes, even with inaccessible storage.
    reads = 0;
    w->lo = guest_base; w->hi = guest_base + 16; w->kind = GW_FILL; w->value = 0x07070707;
    uint8_t *filled = gw_content((void *)guest_base, 16, &seen);
    assert(filled && seen == 7 && !reads);
    for (int i = 0; i < 16; i++) assert(filled[i] == 7);
    free(filled);
    w->kind = GW_OPAQUE;
    assert(!gw_content((void *)guest_base, 16, &seen) && seen == 6);
    w->fence = 11;
    assert(!gw_content((void *)guest_base, 16, &seen) && seen == 7);
}

static void pending_ids(void) {
    static uint8_t st[NP_MAX + 2];
    static treg_ent entries[NP_MAX + 2];
    g_pfb_st = st;
    g_treg = entries;
    g_ntreg = NP_MAX + 2;
    for (int id = 1; id <= NP_MAX+1; id++) {
        g_treg[id].t.serial = id; g_treg[id].t.mem = st+id;
        g_treg[id].t.pool = &test_pool;
        g_treg[id].pgen = id > 2 ? 2 : 1;
        st[id] = PFB_WANT | PFB_MADE | PFB_NULL;
        null_pend_add(id);
    }
    assert(g_nnp == NP_MAX && !(st[NP_MAX+1] & PFB_PENDING));
    st[1] &= ~PFB_NULL;
    g_treg[2].img = 1;
    null_pend_prune();
    assert(g_nnp == NP_MAX-2 && st[1] == (PFB_WANT|PFB_MADE));
    assert(st[2] == (PFB_WANT|PFB_MADE|PFB_NULL));
    null_pend_add(NP_MAX+1); g_treg[2].img = 0; null_pend_add(2);
    assert(g_nnp == NP_MAX && (st[NP_MAX+1] & PFB_PENDING));
    assert(!pool_checks);
    finalized++;
    st[1] |= PFB_NULL; null_pend_add(1);
    assert(g_nnp == 2 && (st[1] & PFB_PENDING) && (st[2] & PFB_PENDING));
    assert(pool_checks > 0);
    int checked = pool_checks;
    null_pend_prune(); assert(pool_checks == checked);
    g_treg[2].t.mem = NULL; null_pend_prune(); assert(g_nnp == 1);
    g_ntreg = 1;
    null_pend_prune();
    assert(!g_nnp);
    for (int id = 1; id <= NP_MAX+1; id++) assert(!(st[id] & PFB_PENDING));
}

static VkResult make_memory(VkDevice dev, const VkMemoryAllocateInfo *ai,
                            const VkAllocationCallbacks *callbacks, VkDeviceMemory *memory) {
    static uintptr_t next;
    assert(ai->allocationSize);
    *memory = (VkDeviceMemory)++next;
    return VK_SUCCESS;
}
static void shared_image(VkDevice dev, const VkImageMemoryRequirementsInfo2 *info, VkMemoryRequirements2 *r) {
    VkMemoryDedicatedRequirements *dedicated = r->pNext;
    assert(dedicated->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS);
    dedicated->requiresDedicatedAllocation = dedicated->prefersDedicatedAllocation = 0;
}
static VkResult bind_memory(VkDevice dev, VkImage im, VkDeviceMemory memory, VkDeviceSize offset) {
    return VK_SUCCESS;
}
static int writes[3][8];
static VkImageView expected;
static void slot_update(VkDevice dev, uint32_t count, const VkWriteDescriptorSet *w,
                        uint32_t moves, const VkCopyDescriptorSet *unused) {
    assert(!moves);
    for (uint32_t i = 0; i < count; i++) {
        assert(w[i].dstSet == g_set && w[i].dstBinding < 3 && w[i].dstArrayElement < 8);
        assert(w[i].pImageInfo->imageView == expected);
        writes[w[i].dstBinding][w[i].dstArrayElement]++;
    }
}
static void destroyed_slots(void) {
    int a, b, c; VkImageView old = (VkImageView)&a, new = (VkImageView)&b, other = (VkImageView)&c;
    uint8_t st[8] = {0};
    treg_ent entries[8] = {0};
    g_pfb_st = st;
    g_treg = entries;
    g_ntreg = 8;
    V.null_desc = 1;
    g_set = (VkDescriptorSet)(uintptr_t)1;
    vk.vkUpdateDescriptorSets = slot_update;
    view_ent v = {.v = new};
    vka_img im = {.views = &v};
    assert(vksm_put(&g_smap, 10, &im));
    vkps_put(&g_sv[0], 1, new, 10, NULL);    // evicted and made again: the new image has its texture's serial
    vkps_put(&g_sv[0], 2, old, 10, NULL);    // still the old image of that texture
    vkps_put(&g_sv[0], 3, other, 20, NULL);  // gone, no new image
    vkps_put(&g_sv[0], 4, other, 30, NULL);  // not destroyed
    vkps_put(&g_sv[2], 5, other, 20, NULL);  // a storage slot
    uint64_t gone[] = {20, 10};
    slots_clear_locked(gone, 2);
    assert(!writes[0][1] && g_sv[0].e[1].v == new && !(st[1] & PFB_NULL));
    assert(writes[0][2] == 1 && (st[2] & PFB_NULL));
    assert(writes[0][3] == 1 && (st[3] & PFB_NULL));
    assert(!writes[0][4] && vkps_serial(&g_sv[0], 4) == 30);
    assert(writes[2][5] == 1 && !st[5]);
    vkps_free(&g_sv[0]); vkps_free(&g_sv[2]);

    im.serial = 10;
    set_number("DM_VK_IMGMEM_READY", 0);
    V.max_alloc = 1ull << 32;
    vk.vkGetImageMemoryRequirements2 = shared_image;
    vk.vkAllocateMemory = make_memory;
    vk.vkBindImageMemory = bind_memory;
    VkMemoryRequirements mr = {.size = 4096, .alignment = 4096};
    assert(!vka_imem_bind_kind(VK_NULL_HANDLE, 0, &mr, 0, &im.m) && im.m.blk);
    drain_ent e = {.im = &im}; drain_stats stats = {0};
    vkps_put(&g_sv[0], 1, new, 10, NULL);
    vkps_put(&g_sv[2], 2, new, 10, NULL);
    load_budget lim = {4, 8, 4096, 1, 1};
    assert(!load_reserve(&e, 1, NULL, &lim, &stats, 0) && stats.budget == 1 && !stats.slot);
    lim = (load_budget){4, 8, 0, 2, 1};
    assert(!load_reserve(&e, 1, NULL, &lim, &stats, 0) && stats.budget == 2 && !stats.slot);
    vkps_put(&g_sv[2], 2, new, 20, NULL);
    lim = (load_budget){4, 8, 4096, 2, 1};
    assert(!load_reserve(&e, 1, NULL, &lim, &stats, 0) && stats.slot == 1 && stats.budget == 2);
    assert(move_slots(&im, NULL, NULL) == MOVE_SLOTS_CONFLICT);
    vkps_put(&g_sv[2], 2, new, 10, NULL);
    lim = (load_budget){4, 8, 4096, 2, 1};
    // Sufficient slot budget reaches the allocator. The only block is the
    // source itself, so the real allocator cannot find a destination.
    assert(!load_reserve(&e, 1, NULL, &lim, &stats, 0) && !lim.visits && !lim.writes);
    assert(stats.slot == 1 && stats.budget == 2 && stats.no_fit == 1 && !stats.skipped);
    vka_imem_free(&im.m);
    view_ent replacement = {.v = old}; vka_img dest = {.views = &replacement, .serial = 10};
    expected = old;
    assert(move_slots(&im, &dest, NULL) == MOVE_SLOTS_OK);
    assert(writes[0][1] == 1 && writes[2][2] == 1 && g_sv[0].e[1].v == old && g_sv[2].e[2].v == old);
    vkps_free(&g_sv[0]); vkps_free(&g_sv[2]);
}

// A buffer copy has a view of its own and no entry in the ordinary image map.
static void buffer_log(void) {
    set_number("DM_VK_ID_LOG", 5);
    tex_t t = {.serial = 123, .d.target = NVN_TEXTURE_TARGET_BUFFER};
    mtl_reg_tex(5, &t, NULL);
    buffer_view = (VkImageView)(uintptr_t)99;
    VkWriteDescriptorSet w; VkDescriptorImageInfo ii; uint64_t serial;
    pthread_mutex_lock(&g_tmu);
    write_tex(5, (VkCommandBuffer)(uintptr_t)1, &w, &ii, &serial);
    pthread_mutex_unlock(&g_tmu);
    assert(ii.imageView == buffer_view && w.dstArrayElement == 5 && !serial);
}

// Run prepare with a filled buffer copy, then let that copy expire. The fake
// device must receive the second write before the first view can be destroyed.
static void buffer_expired(int replace) {
    g_set = (VkDescriptorSet)(uintptr_t)1;
    g_ntex_slots = g_nimg_slots = 8;
    static uint8_t flags[8]; g_pfb_st = flags;
    V.null_desc = replace != 3;
    if (replace == 2) V.driver_id = VK_DRIVER_ID_QUALCOMM_PROPRIETARY;
    vka_pool_zero[2] = (VkImageView)(uintptr_t)71;
    vk.vkUpdateDescriptorSets = slot_update;
    tex_t t = {.serial = 123, .d.target = NVN_TEXTURE_TARGET_BUFFER, .d.format = NVN_FORMAT_R32UI};
    mtl_reg_tex(5, &t, NULL);
    if (replace == 5) {   // the ID named an ordinary texture before, and the list has no filled copy yet
        assert(slot_put_locked(0, 5, (VkImageView)(uintptr_t)55, 77, 2));
        expected = VK_NULL_HANDLE;
        vka_tex_prepare(vka_rp_cb());
        assert(writes[0][5] == 1 && !g_sv[0].e[5].v && !g_sv[0].e[5].serial);
        vkps_free(g_sv);
        return;
    }
    expected = buffer_view = (VkImageView)(uintptr_t)99;
    vka_tex_prepare(vka_rp_cb());
    assert(writes[0][5] == 1 && g_sv[0].e[5].v == buffer_view);
    buffer_view = VK_NULL_HANDLE;
    expected = replace == 2 || replace == 3 ? vka_pool_zero[2] : VK_NULL_HANDLE;
    if (replace == 4) {
        g_nimg_slots = 2;
        mtl_reg_image(5, &t, NULL);
    } else if (replace == 1) {
        t.serial++;
        t.d.target = NVN_TEXTURE_TARGET_2D;
        mtl_reg_tex(5, &t, NULL);
    } else dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, 5);
    vka_tex_prepare(vka_rp_cb());
    assert(writes[0][5] == 2 && !g_sv[0].e[5].v);
    vkps_free(g_sv);
}
