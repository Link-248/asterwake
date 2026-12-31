// The two QNN graphs of FSR 4 frame generation on the NPU (vka_fsr4_qnn.c)
#pragma once
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef NX_NPU_API_ONLY
#include "fsr4npu/qnn_abi.h"
#endif

#if defined(__ANDROID__) && !defined(NX_LINUX) && defined(NX_FSR4_NPU) && NX_FSR4_NPU

enum {
    // FSR 4.0.2 ML frame interpolation (1080p: Stage 1 240x144x6 -> 240x144x4 fp16, Stage 3 480x272x24 -> 480x272x5 fp16)
    VKA_FSR4_FG_S1_IN_OFF      = 0u,
    VKA_FSR4_FG_S1_IN_BYTES    = 414720u,
    VKA_FSR4_FG_S1_OUT_OFF     = 417792u,
    VKA_FSR4_FG_S1_OUT_BYTES   = 276480u,
    VKA_FSR4_FG_S3_IN_OFF      = 696320u,
    VKA_FSR4_FG_S3_IN_BYTES    = 6266880u,
    VKA_FSR4_FG_S3_OUT_OFF     = 6963200u,
    VKA_FSR4_FG_S3_OUT_BYTES   = 1305600u,
    VKA_FSR4_FG_AHB_BYTES      = 8269824u,
    VKA_FSR4_FG_STAGE_FLOW     = 0,
    VKA_FSR4_FG_STAGE_FUSE     = 1,
};

typedef struct vka_fsr4_qnn_fg vka_fsr4_qnn_fg;

vka_fsr4_qnn_fg *vka_fsr4_qnn_fg_init(const char *fsr4_dir, const char *power_mode);
void            *vka_fsr4_qnn_fg_ahb(const vka_fsr4_qnn_fg *q);
int              vka_fsr4_qnn_fg_exec(vka_fsr4_qnn_fg *q, int stage, double *out_ms);
void             vka_fsr4_qnn_fg_free(vka_fsr4_qnn_fg *q);

#endif
