// SPDX-License-Identifier: GPL-3.0-or-later
#include "vulkan/npu_devices.h"
#include <dlfcn.h>
#include <jni.h>
#include <stdio.h>
#include "vulkan/mlfg_arch.h"

JNIEXPORT jint JNICALL Java_dev_nxnative_android_devices_NpuDevice_graphArch(JNIEnv *env, jclass cls) {
    (void)env;
    (void)cls;
    return mlfg_device_arch();
}

// This verifies one quantized operation, independently of QNN or the game renderer.
static int check_add(const ANeuralNetworksDevice *device) {
    ANeuralNetworksModel *model = NULL;
    ANeuralNetworksCompilation *compilation = NULL;
    ANeuralNetworksExecution *execution = NULL;
    const uint32_t dims[] = {1, 16, 16, 1};
    ANeuralNetworksOperandType t = {ANEURALNETWORKS_TENSOR_QUANT8_ASYMM, 4, dims, .5f, 128};
    ANeuralNetworksOperandType a = {ANEURALNETWORKS_INT32, 0, NULL, 0, 0};
    const int32_t activation = ANEURALNETWORKS_FUSED_NONE;
    const uint32_t inputs[] = {0, 1, 2}, output = 3;
    uint8_t x[256], y[256], z[256] = {0};
    for (unsigned i = 0; i < sizeof x; ++i) {
        x[i] = 128 + (i % 32);
        y[i] = 128 + (i % 13);
    }
    int passed = 0;
    if (ANeuralNetworksModel_create(&model) ||
        ANeuralNetworksModel_addOperand(model, &t) ||
        ANeuralNetworksModel_addOperand(model, &t) ||
        ANeuralNetworksModel_addOperand(model, &a) ||
        ANeuralNetworksModel_addOperand(model, &t) ||
        ANeuralNetworksModel_setOperandValue(model, 2, &activation, sizeof activation) ||
        ANeuralNetworksModel_addOperation(model, ANEURALNETWORKS_ADD, 3, inputs, 1, &output) ||
        ANeuralNetworksModel_identifyInputsAndOutputs(model, 2, inputs, 1, &output) ||
        ANeuralNetworksModel_finish(model) ||
        !dm_compile_one(model, device, &compilation) ||
        ANeuralNetworksCompilation_setTimeout(compilation, 2000000000ULL) ||
        ANeuralNetworksCompilation_finish(compilation) ||
        ANeuralNetworksExecution_create(compilation, &execution) ||
        ANeuralNetworksExecution_setInput(execution, 0, NULL, x, sizeof x) ||
        ANeuralNetworksExecution_setInput(execution, 1, NULL, y, sizeof y) ||
        ANeuralNetworksExecution_setOutput(execution, 0, NULL, z, sizeof z) ||
        ANeuralNetworksExecution_setTimeout(execution, 500000000ULL) ||
        ANeuralNetworksExecution_compute(execution)) goto done;
    passed = dm_npu_add_ok(x, y, z, sizeof z);
done:
    ANeuralNetworksExecution_free(execution);
    ANeuralNetworksCompilation_free(compilation);
    ANeuralNetworksModel_free(model);
    return passed;
}

JNIEXPORT jboolean JNICALL Java_dev_nxnative_android_devices_NpuDevice_canLoadFastRpc(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    // Both packaged graphics implementations require the app-visible vendor transport.
    void *lib = dlopen("libcdsprpc.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return JNI_FALSE;
    dlclose(lib);
    return JNI_TRUE;
}

JNIEXPORT jobjectArray JNICALL Java_dev_nxnative_android_devices_NpuDevice_testDrivers(JNIEnv *env, jclass cls) {
    (void)cls;
    uint32_t count = 0;
    if (ANeuralNetworks_getDeviceCount(&count) || count > INT32_MAX) return NULL;
    jclass string = (*env)->FindClass(env, "java/lang/String");
    if (!string) return NULL;
    jobjectArray rows = (*env)->NewObjectArray(env, (jsize)count, string, NULL);
    if (!rows) return NULL;
    for (uint32_t i = 0; i < count; ++i) {
        ANeuralNetworksDevice *d = dm_accelerator(i);
        if (!d) continue;
        const char *name = NULL;
        char row[128];
        row[0] = check_add(d) ? '+' : '-';
        if (ANeuralNetworksDevice_getName(d, &name) || !name || !*name)
            snprintf(row + 1, sizeof row - 1, "NNAPI #%u", i);
        else {
            size_t j = (size_t)snprintf(row + 1, sizeof row - 1, "NNAPI #%u · ", i) + 1;
            for (; j < sizeof row - 1 && *name; ++j, ++name)
                row[j] = *name >= 32 && *name <= 126 ? *name : '?';
            row[j] = 0;
        }
        jstring label = (*env)->NewStringUTF(env, row);
        if (!label) return NULL;
        (*env)->SetObjectArrayElement(env, rows, (jsize)i, label);
        (*env)->DeleteLocalRef(env, label);
        if ((*env)->ExceptionCheck(env)) return NULL;
    }
    return rows;
}
