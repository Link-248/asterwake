#pragma once

static int library_newer(const char *p, time_t mtime, const char *best, time_t bt) {
    return !*best || mtime > bt || (mtime == bt && strcmp(p, best) > 0);
}

static void library_fallback(const char *dir, const char *path, const char *game, char best[1024]) {
    char sd[1024]; best[0] = 0; time_t bt = 0; snprintf(sd, sizeof sd, "%s/shaders", dir);
    DIR *d = opendir(sd); struct dirent *de;
    while (d && (de = readdir(d))) {
        if (strncmp(de->d_name, DMSH_VK_DIR_PREFIX, strlen(DMSH_VK_DIR_PREFIX))) continue;
        char p[1024]; struct stat st; vka_shlib t; char e2[256];
        if (snprintf(p, sizeof p, "%s/%s/" DMSH_VK_LIB_FILE, sd, de->d_name) >= (int)sizeof p || stat(p, &st) || !strcmp(p, path)) continue;
        if (vka_shlib_open(&t, p, DM_SHADERS_VERSION, game, DM_LIBRARY_VERSION, e2, sizeof e2)) {
            vka_shlib_close(&t);
            if (library_newer(p, st.st_mtime, best, bt)) { snprintf(best, 1024, "%s", p); bt = st.st_mtime; }
        } else VLOGQ(shader, "shader library %s not usable here: %s", p, e2);
    }
    if (d) closedir(d);
}
