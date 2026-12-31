// A damaged SP must not turn an abort into a second fault while printing its stack.
#include "guest/crash.c"
#include <assert.h>
#include <sys/wait.h>

static int check(uint64_t sp, const char *frame) {
    int fd[2];
    assert(!pipe(fd));
    pid_t p = fork();
    assert(p >= 0);
    if (!p) {
        close(fd[0]);
        assert(dup2(fd[1], STDERR_FILENO) == STDERR_FILENO);
        close(fd[1]);
        ucontext_t uc = {0};
        __typeof__(*uc.uc_mcontext) mc = {0};
        uc.uc_mcontext = &mc;
        PLAT_UC_SP(&uc) = sp;
        siginfo_t si = {0};
        crash_install();
        on_crash(SIGABRT, &si, &uc);
        _exit(1);
    }
    close(fd[1]);
    FILE *f = fdopen(fd[0], "r");
    char line[1024];
    int found = 0, status;
    while (fgets(line, sizeof line, f)) if (strstr(line, "stack scan sp=") && strstr(line, frame)) found = 1;
    fclose(f);
    assert(waitpid(p, &status, 0) == p);
    printf("%s in scan: %d, child status %#x\n", frame, found, status);
    return found && WIFEXITED(status) && WEXITSTATUS(status) == 128 + SIGABRT;
}

int main(void) {
    size_t page = plat_page_size();
    uint8_t *mem = mmap(NULL, 3 * page, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
    assert(mem != MAP_FAILED && !mprotect(mem + page, page, PROT_READ | PROT_WRITE));
    static module_t mod = {.name = "test", .base = (uint8_t *)0x120000000ull, .size = 4096};
    g_mod = &mod;
    g_nmod = 1;
    *(uint64_t *)(mem + page) = *(uint64_t *)(mem + 2 * page - 8) = (uintptr_t)mod.base + 32;
    int ok = check((uintptr_t)mem + page - 64, "[+64]test+0x20");   // SP in the lower guard
    ok &= check((uintptr_t)mem + page + 16, "[-16]test+0x20");      // only the start of the dump is unreadable
    ok &= check((uintptr_t)mem + 2 * page - 48, "[+40]test+0x20"); // scan crosses into the upper guard
    munmap(mem, 3 * page);
    return !ok;
}
