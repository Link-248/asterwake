// A QNN graph of the FSR 4 upscaler on the NPU (fsr4_qnn.c)
#pragma once

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef NX_NPU_API_ONLY
#include "qnn_abi.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum { WL_FSR4_PASS0_WB_BYTES = 1056u };

typedef struct wl_fsr4_qnn wl_fsr4_qnn;

wl_fsr4_qnn *wl_fsr4_qnn_init_wpack_layout(const char *fsr4_dir, const char *wpack_rel,
                                           const char *cache_rel, const char *graph_name,
                                           const char *power_mode,
                                           size_t total_ahb_bytes,
                                           const uint64_t in_offs[2], const uint64_t out_offs[2]);
void        *wl_fsr4_qnn_ahb(const wl_fsr4_qnn *q);
void        *wl_fsr4_qnn_mapped(const wl_fsr4_qnn *q);
int          wl_fsr4_qnn_exec_offsets_zc(wl_fsr4_qnn *q, int slot,
                                         uint64_t in_off, uint32_t in_bytes,
                                         uint64_t out_off, uint32_t out_bytes,
                                         int zero_copy, double *out_ms);
int          wl_fsr4_qnn_set_power_mode(wl_fsr4_qnn *graph, const char *power_mode);
const char  *wl_fsr4_qnn_last_error(void);
void         wl_fsr4_qnn_free(wl_fsr4_qnn *q);

#ifdef __cplusplus
}
#endif
