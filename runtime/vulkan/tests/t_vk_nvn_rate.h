// What DM_VK_RATE_LOG says of a shading rate image: a 4x2 one over a 64x32 target, four texels of entry 0 (every pixel), two of entry 4 (1x2), one of 8 (2x2), one of 15 (4x4)
static void g_rateimage(void) {
    static const uint8_t texel[8] = {0, 0, 0, 0, 4, 4, 8, 15}; uint32_t pal[16]; for (int i = 0; i < 16; i++) pal[i] = (i < 8 ? 0x77775555u : 0xb8baa888u) >> 4 * (i & 7) & 15;
    void (*palette)(NVNcommandBuffer *, int, int, const uint32_t *) = proc("nvnCommandBufferShadingRateImagePalette"); void (*image)(NVNcommandBuffer *, const NVNtexture *, const NVNtextureView *) = proc("nvnCommandBufferBindShadingRateImage");
    NVNtexture *s = TEX(NVN_FORMAT_R8UI, .w = 4, .h = 2), *t = TEX(NVN_FORMAT_RGBA8, .w = 64, .h = 32); memcpy(base + O_BUF, texel, sizeof texel); begin(); from_buf(s, NULL, 0, 0, 0, 4, 2, 1, 0); submit();
    char b[8192] = {0}; FILE *f = tmpfile(); CHECK(f); int keep = dup(2); fflush(stderr); dup2(fileno(f), 2);
    for (int k = 0; k < 2; k++) { mtl_set_frame(50000 + 10 * k); begin(); states(); target(t, NULL); palette(&cmd, 0, 16, pal); image(&cmd, s, NULL); clearf(0, 0, 0, 0); quad(S_VS, S_FSF, (float[4]){1, 1, 1, 1}, 16, 0.5f); image(&cmd, NULL, NULL); submit(); }
    fflush(stderr); dup2(keep, 2); close(keep); rewind(f); size_t n = fread(b, 1, sizeof b - 1, f); fclose(f); fwrite(b, 1, n, stderr);
    T(strstr(b, "64x32 target: the console saves 33.6% of the pixel shader runs; entries: 0 (rate 5) 50.0% 4 (rate 7) 25.0% 8 (rate 8) 12.5% 15 (rate 11) 12.5%"), "the log does not tell what a shading rate image holds");
    free(s); free(t);
}
