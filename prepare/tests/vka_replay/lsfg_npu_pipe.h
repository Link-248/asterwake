// Stand-ins for the optional service headers.
typedef struct lsfg_npu_pipe lsfg_npu_pipe;
typedef struct { struct { int history; } done; int sets; double ms[4]; int mot_direct; } lsfg_npu_answer;
enum { LSFG_NPU_GENS = 3, LSFG_NPU_HELLO_TIMEOUT_MS = 1000 };
#define LSFG_NPU_LEVELS 7
#define LSFG_NPU_IMAGES 3
typedef struct { uint32_t off, w, h, ch, bytes; char name[12]; } lsfg_npu_region;
typedef struct { uint64_t mem_size; int nmotion; lsfg_npu_region mip[7],motion[3]; } lsfg_npu_msg;
typedef struct {
    uint32_t w[7], h[7], ow, oh;
    uint8_t *mip[7];
    uint16_t *mot[3][3];
    int mip_direct, mot_direct;
} lsfg_npu_xfer;
typedef struct {
    void (*log)(void *, const char *);
    int (*wait_inputs)(void *, uint64_t, int);
    void (*answered)(void *);
} lsfg_npu_host;
lsfg_npu_pipe *lsfg_npu_pipe_new(lsfg_npu_host *);
int lsfg_npu_pipe_start(lsfg_npu_pipe *);
#define lsfg_npu_pipe_set_connect(...) abort()
const lsfg_npu_msg *lsfg_npu_pipe_layout(lsfg_npu_pipe *);
int lsfg_npu_pipe_mem_fd(lsfg_npu_pipe *);
int lsfg_npu_pipe_out_f16(lsfg_npu_pipe *);
#define lsfg_npu_pipe_service(...) (abort(), 0)
int lsfg_npu_pipe_motion_ok(lsfg_npu_pipe *);
size_t lsfg_npu_pipe_gen_cap(lsfg_npu_pipe *);
int lsfg_npu_pipe_answered(lsfg_npu_pipe *);
int lsfg_npu_pipe_join(lsfg_npu_pipe *, lsfg_npu_answer *);
void lsfg_npu_pipe_mot_release(lsfg_npu_pipe *, uint64_t);
void lsfg_npu_pipe_close(lsfg_npu_pipe *);
void lsfg_npu_pipe_post(lsfg_npu_pipe *, uint64_t, uint64_t, lsfg_npu_xfer *, int, int, int, int);
static int lsfg_npu_motion_place(const char *name, int channels, int *img, int *ch) {
    *ch = 0; *img = name[0]-'0'; return 1;
}
