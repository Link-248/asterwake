// Stream a single NCZ frame through the same zstd decoder used for compressed game files.
#include <jni.h>
#include <stdint.h>
#include <stdlib.h>
#include <zstd.h>

#define CHUNK (128 * 1024)

static void fail(JNIEnv *env, const char *message) {
    jclass cls = (*env)->FindClass(env, "java/io/IOException");
    if (cls) (*env)->ThrowNew(env, cls, message);
}

JNIEXPORT void JNICALL Java_dev_nxnative_android_formats_Ncz_00024ZstdStream_inflate(
        JNIEnv *env, jclass cls, jobject src, jlong pos, jlong length, jlong expected, jobject sink) {
    (void)cls;
    if (pos < 0 || length <= 0 || length > INT64_MAX - pos || expected <= 0) {
        fail(env, "Invalid NCZ frame bounds");
        return;
    }
    jclass source_type = (*env)->GetObjectClass(env, src);
    if (!source_type) return;
    jmethodID read = (*env)->GetMethodID(env, source_type, "read", "(J[BII)V");
    if (!read) return;
    jclass sink_type = (*env)->GetObjectClass(env, sink);
    if (!sink_type) return;
    jmethodID write = (*env)->GetMethodID(env, sink_type, "write", "([BI)V");
    if (!write) return;
    jbyteArray buffer = (*env)->NewByteArray(env, CHUNK);
    if (!buffer) return;
    ZSTD_DCtx *dc = ZSTD_createDCtx();
    char *mem = malloc(2 * CHUNK);
    if (!dc || !mem || ZSTD_isError(ZSTD_DCtx_setParameter(dc, ZSTD_d_windowLogMax, 27))) {
        fail(env, "Could not allocate the NCZ decoder");
        goto done;
    }
    ZSTD_inBuffer in = {mem, 0, 0};
    for (;;) {
        if (in.pos == in.size && length) {
            jint take = length < CHUNK ? (jint)length : CHUNK;
            (*env)->CallVoidMethod(env, src, read, pos, buffer, 0, take);
            if ((*env)->ExceptionCheck(env)) break;
            (*env)->GetByteArrayRegion(env, buffer, 0, take, (jbyte *)mem);
            if ((*env)->ExceptionCheck(env)) break;
            in.size = (size_t)take;
            in.pos = 0;
            pos += take;
            length -= take;
        }
        ZSTD_outBuffer out = {mem + CHUNK, CHUNK, 0};
        size_t before = in.pos;
        size_t left = ZSTD_decompressStream(dc, &out, &in);
        if (ZSTD_isError(left)) { fail(env, ZSTD_getErrorName(left)); break; }
        if ((jlong)out.pos > expected) { fail(env, "NCZ frame exceeds declared size"); break; }
        if (out.pos) {
            (*env)->SetByteArrayRegion(env, buffer, 0, (jsize)out.pos, (const jbyte *)out.dst);
            if ((*env)->ExceptionCheck(env)) break;
            (*env)->CallVoidMethod(env, sink, write, buffer, (jint)out.pos);
            if ((*env)->ExceptionCheck(env)) break;
            expected -= (jlong)out.pos;
        }
        if (!left) {
            if (length || in.pos != in.size || expected) fail(env, "NCZ frame length mismatch");
            break;
        }
        if (before == in.pos && !out.pos) { fail(env, "Incomplete NCZ zstd frame"); break; }
    }
done:
    ZSTD_freeDCtx(dc);
    free(mem);
}
