// Ask for the same set directly. An independent library must have this
// layout, including the space for its partner's descriptors.
static uint64_t alone(int fs, vka_shader *s, uint32_t pad) {
    vka_shader *stages[VKA_NSTAGE] = {0};
    stages[fs] = s;
    vka_layout layout;
    assert(layout_pad(stages, 0, pad, &layout));
    return layout.id;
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
        assert(part_layout_of(sh, &both, 0).id == both.id);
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
    assert(part_layout_of(sh, &both, 0).id == both.id && part_layout_of(sh, &both, 1).id == alone(1, &fs, 16));
    c.binding = VKA_PAD_BINDING; assert(part_layout_of(sh, &both, 0).id == both.id);
    vka_free_parts = 0; assert(part_layout_of(sh, &both, 0).id == both.id);
}
