// Ask for the same set directly. An independent library must have this
// layout, including the space for its partner's descriptors.
static uint64_t alone(int fs, vka_shader *s, uint32_t pad) {
    vka_shader *stages[VKA_NSTAGE] = {0};
    stages[fs] = s;
    vka_layout layout;
    assert(layout_pad(stages, 0, pad, &layout));
    return layout.id;
}

// The part of a vertex and a geometry shader: the same layout with every pixel shader, each descriptor where the whole pipeline has it
static uint64_t with_geometry(vka_shader *const sh[VKA_NSTAGE], uint32_t pad) {
    vka_shader *own[VKA_NSTAGE] = {sh[0], NULL, sh[2]};
    lkey k[2] = {0}; uint32_t n = 0, units[2] = {0}, j = 0;
    assert(layout_key(&k[0], own, 0, pad, &n) == 1 && layout_key(&k[1], sh, 0, 0, &n) == 1);
    for (uint32_t i = 0; i < k[0].n; i++) {
        const lbind *b = &k[0].b[i];
        if (b->binding != VKA_PAD_BINDING && b->binding != VKA_PAD_LAST) {
            for (; k[1].b[j].binding != b->binding; j++) { assert(j + 1 < k[1].n); units[1] += vka_pad_size(k[1].b[j].desc, V.ssbo_units) * k[1].b[j].count; }
            assert(units[0] == units[1]);
        }
        units[0] += vka_pad_size(b->desc, V.ssbo_units) * b->count;
    }
    vka_layout layout;
    assert(layout_pad(own, 0, pad, &layout));
    return layout.id;
}

static unsigned geometry_count;
static VkResult geometry_set(VkDevice d, const VkDescriptorSetLayoutCreateInfo *info,
                             const VkAllocationCallbacks *alloc, VkDescriptorSetLayout *out) {
    assert(info->bindingCount == geometry_count + 1);
    for (unsigned i = 0; i < geometry_count; i++) {
        const VkDescriptorSetLayoutBinding *b = &info->pBindings[i];
        assert(b->binding == DMSH_VK_STAGE_GS * DMSH_VK_STAGE_BINDINGS + i);
        assert(b->descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE && b->stageFlags == VK_SHADER_STAGE_GEOMETRY_BIT);
    }
    const VkDescriptorSetLayoutBinding *claim = &info->pBindings[geometry_count];
    assert(claim->binding > info->pBindings[geometry_count - 1].binding);
    assert(claim->binding == (geometry_count < DMSH_VK_STAGE_BINDINGS ? 255 : 389));
    assert(claim->descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && claim->stageFlags == VK_SHADER_STAGE_GEOMETRY_BIT);
    *out = (VkDescriptorSetLayout)1;
    return VK_SUCCESS;
}

static void geometry_claim(void) {
    dmsh_vk_bind b[DMSH_VK_STAGE_BINDINGS];
    for (unsigned i = 0; i < DMSH_VK_STAGE_BINDINGS; i++)
        b[i] = (dmsh_vk_bind){.binding = 192 + i, .count = 1, .desc = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE};
    dmsh_vk_entry e = {.stage = DMSH_VK_STAGE_GS, .bind_count = DMSH_VK_STAGE_BINDINGS};
    vka_shader gs = {.e = &e, .b = b, .gs_fx = 1}, *sh[VKA_NSTAGE] = {[2] = &gs};
    vk.vkCreateDescriptorSetLayout = geometry_set;
    for (geometry_count = 63; geometry_count <= 64; geometry_count++) {
        b[63] = geometry_count == 63 ? (dmsh_vk_bind){.set = DMSH_VK_SET_POOL, .kind = DMSH_VK_KIND_TEX_POOL} :
                                      (dmsh_vk_bind){.binding = 255, .count = 1, .desc = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE};
        gs.gs_binding = vka_gs_claim_binding(&e, b);
        vka_layout lay = {0};
        assert(layout_slow(sh, 0, 0, &lay, 1));
        assert(lay.ndesc == geometry_count + 1);
    }
}

// DM_VK_FREE_PARTS=2: a large vertex shader binds behind the pixel shader, whose part starts at 16 as with any other partner
static void large_vertex(void) {
    const vka_layout both = {.id = 3};
    dmsh_vk_entry v = {.stage=DMSH_VK_STAGE_VS, .bind_count=1}, f = {.stage=DMSH_VK_STAGE_FS, .bind_count=1}, g = {.stage=DMSH_VK_STAGE_GS, .bind_count=1};
    dmsh_vk_bind large = {.binding=VKA_VS_LAST, .count=20, .desc=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER}, pixel = {.binding=256, .count=17, .desc=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
    dmsh_vk_bind mid = {.binding=192, .count=17, .desc=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
    vka_shader vs = {.e=&v, .b=&large}, fs = {.e=&f, .b=&pixel}, gs = {.e=&g, .b=&mid}, *sh[VKA_NSTAGE] = {&vs, &fs};
    vka_free_parts = vka_large_last = 1;
    assert(vs_units(sh) == 16 && part_layout_of(sh, &both, 0).id == alone(0, &vs, 16 + 32) && part_layout_of(sh, &both, 1).id == alone(1, &fs, 16));
    pixel.count = 16;
    assert(part_layout_of(sh, &both, 0).id == alone(0, &vs, 16 + 16) && part_layout_of(sh, &both, 1).id == alone(1, &fs, 16));
    pixel.binding = VKA_PAD_LAST; assert(!vs_units(sh) && part_layout_of(sh, &both, 0).id == both.id); pixel.binding = 256;   // the second padding's place is taken
    sh[2] = &gs; assert(vs_units(sh) == 32 && part_layout_of(sh, &both, 0).id == with_geometry(sh, 32 + 16) && part_layout_of(sh, &both, 1).id == alone(1, &fs, 32)); sh[2] = NULL;
    large.binding = 0; assert(vs_units(sh) == 32 && part_layout_of(sh, &both, 0).id == alone(0, &vs, 0));   // not moved: as before
    // Past 64 bindings the records may start with an overflow slot, which says nothing about where the range starts
    dmsh_vk_bind wide[2] = {{.binding=DMSH_VK_OVERFLOW_BASE, .count=1, .desc=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER}, {.binding=3, .count=1, .desc=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER}};
    dmsh_vk_entry w = {.stage=DMSH_VK_STAGE_VS, .bind_count=2}; vka_shader many = {.e=&w, .b=wide};
    assert(vka_shader_bind_base(&many) == 0);
    wide[0].binding += VKA_VS_LAST; wide[1].binding += VKA_VS_LAST; assert(vka_shader_bind_base(&many) == VKA_VS_LAST);
    vka_free_parts = vka_large_last = 0;
}

static void part_layouts(void) {
    const vka_layout both = {.id = 3};
    dmsh_vk_entry v = {.stage=DMSH_VK_STAGE_VS, .bind_count=1}, f = {.stage=DMSH_VK_STAGE_FS, .bind_count=1};
    dmsh_vk_bind a = {.binding=1, .count=10, .desc=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
    dmsh_vk_bind b = {.binding=256, .count=1, .desc=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
    vka_shader vs = {.e=&v, .b=&a}, fs = {.e=&f, .b=&b}, *sh[VKA_NSTAGE] = {&vs, &fs};
    setenv("DM_VK_PRE_LAYOUT", "1", 1); vka_env_gen++;
    for (int first = 0; first <= 1; first++) for (int mesh = 0; mesh <= 1; mesh++) {
        vka_vs_base = first ? 320 : 0;
        vs.memu = mesh ? 2 : 0;
        assert(part_layout_of(sh, &both, 0).id == (mesh || first ? both.id : alone(0, &vs, 0)));
        assert(part_layout_of(sh, &both, 1).id == (first ? alone(1, &fs, 0) : both.id));
    }
    vka_vs_base = 0;
    vka_free_parts = 1;
    for (int mesh = 1; mesh >= 0; mesh--) {
        vs.memu = mesh ? 2 : 0;
        assert(part_layout_of(sh, &both, 0).id == (mesh ? both.id : alone(0, &vs, 0)));
        assert(part_layout_of(sh, &both, 1).id == alone(1, &fs, 16));
    }
    dmsh_vk_bind c = a;
    vka_shader more = {.e=&v, .b=&c};
    dmsh_vk_entry tc = {.stage=DMSH_VK_STAGE_TCS};
    vka_shader control_stage = {.e=&tc};
    for (int st = 2; st < VKA_NSTAGE; st++) for (int how = 0; how < 3; how++) {
        sh[st] = &more;
        c.binding = how == 1 ? VKA_PAD_BINDING : 192;
        more.gs_fx = how == 2;
        int fits = st < 5 && !how;
        assert(vs_units(sh) == (fits ? 32 : 0));
        if (st == 4) {
            // With a generated control stage both libraries need the joined push range.
            assert(part_layout_of(sh, &both, 0).id == both.id && part_layout_of(sh, &both, 1).id == both.id);
            sh[3] = &control_stage;
        }
        assert(part_layout_of(sh, &both, 0).id == (fits && st == 2 ? with_geometry(sh, 0) : both.id));
        assert(part_layout_of(sh, &both, 1).id == (fits ? alone(1, &fs, 32) : both.id));
        vka_free_parts = 0;
        assert(!vs_units(sh) && part_layout_of(sh, &both, 1).id == both.id);
        vka_free_parts = 1;
        sh[st] = sh[3] = NULL;
    }
    more.gs_fx = 0;
    sh[2] = sh[4] = &more; sh[3] = &control_stage;
    assert(part_layout_of(sh, &both, 0).id == both.id);
    V.driver_id = VK_DRIVER_ID_MESA_TURNIP;
    for (unsigned count = 1; count <= 4; count++) {
        b.count = count;
        assert(part_layout_of(sh, &both, 0).id == both.id);
        assert(part_layout_of(sh, &both, 1).id == alone(1, &fs, 32));
    }
    b.binding = 5; assert(part_layout_of(sh, &both, 0).id == both.id); b.binding = 256;
    c.binding = 300; assert(part_layout_of(sh, &both, 0).id == both.id); c.binding = 192;
    sh[3] = sh[4] = NULL;
    c.count = 5;
    assert(part_layout_of(sh, &both, 0).id == with_geometry(sh, 0) && part_layout_of(sh, &both, 1).id == alone(1, &fs, 16));
    c.binding = VKA_PAD_BINDING; assert(part_layout_of(sh, &both, 0).id == both.id);
    vka_free_parts = 0; assert(part_layout_of(sh, &both, 0).id == both.id);
    large_vertex();
    geometry_claim();
}
