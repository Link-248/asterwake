// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <android/hardware_buffer.h>
#include <errno.h>
#include <jni.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define NX_NPU_API_ONLY
#include "vulkan/fsr4npu/fsr4_qnn.h"
#include "vulkan/fsr4npu/fsr4_size.h"
#include "vulkan/vka_fsr4_qnn.h"

// One connected stream per graph. No paths, model data or pointers cross it.
// Both ends are arm64. A shared buffer handle follows a successful open exactly once.
enum { LITE, SMALL, FRAME, EXEC, POWER };
static const char *const modes[] = {"balanced", "burst", "async_eco", "async_mid", "idle", "turbo"};
enum { MODE_COUNT = sizeof modes / sizeof modes[0] };
typedef struct { uint8_t op, arg, mode; } Request;
typedef struct { uint32_t ok, micros; } Reply;

static inline bool transfer(int fd, void *p, size_t left, bool writing) {
    while (left) {
        ssize_t n = writing ? send(fd, p, left, MSG_NOSIGNAL) : recv(fd, p, left, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        left -= n;
        p = (char *)p + n;
    }
    return true;
}
