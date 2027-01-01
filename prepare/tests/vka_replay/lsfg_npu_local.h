// Only the motion worker runs here. No connection to a DSP.
typedef struct { void (*log)(void *, const char *); const char *dsp_dir, *params_dir, *dll_path; } lsfg_npu_local_config;
typedef struct { int rc; const char *reason; } lsfg_npu_local_status;
void lsfg_npu_local_config_init(lsfg_npu_local_config *);
int lsfg_npu_local_check_dll(lsfg_npu_local_config *, char *, size_t);
int lsfg_npu_local_probe(lsfg_npu_local_config *, lsfg_npu_local_status *);
