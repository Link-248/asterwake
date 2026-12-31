#include <jni.h>
#include "extras/companion.h"

#define JNI_METHOD(name) Java_dev_nxnative_android_play_Companion_##name
JNIEXPORT void JNICALL JNI_METHOD(arm)(JNIEnv *env, jclass cls) { nxhost_companion_arm(); }
JNIEXPORT jint JNICALL JNI_METHOD(open)(JNIEnv *env, jclass cls, jstring path, jstring data, jlong title, jstring build, jint w, jint h) {
    const char *dir = (*env)->GetStringUTFChars(env, path, NULL);
    if (!dir) return -1;
    const char *state = (*env)->GetStringUTFChars(env, data, NULL);
    int result = -1;
    if (state) {
        const char *id = (*env)->GetStringUTFChars(env, build, NULL);
        if (id) {
            result = nxhost_companion_open(dir, state, (uint64_t)title, id, w, h);
            (*env)->ReleaseStringUTFChars(env, build, id);
        }
        (*env)->ReleaseStringUTFChars(env, data, state);
    }
    (*env)->ReleaseStringUTFChars(env, path, dir);
    return result;
}
JNIEXPORT void JNICALL JNI_METHOD(close)(JNIEnv *env, jclass cls) { nxhost_companion_close(); }
JNIEXPORT void JNICALL JNI_METHOD(tick)(JNIEnv *env, jclass cls) { nxhost_companion_tick(); }
JNIEXPORT void JNICALL JNI_METHOD(present)(JNIEnv *env, jclass cls, jboolean shown) { nxhost_companion_present(shown); }
JNIEXPORT void JNICALL JNI_METHOD(panel)(JNIEnv *env, jclass cls, jint w, jint h) { nxhost_companion_panel(w, h); }
JNIEXPORT void JNICALL JNI_METHOD(touch)(JNIEnv *env, jclass cls, jint finger, jint x, jint y, jboolean down) { nxhost_companion_touch(finger, x, y, down); }
JNIEXPORT void JNICALL JNI_METHOD(battery)(JNIEnv *env, jclass cls, jint percent, jboolean charging) {
    nxhost_companion_battery(percent, charging);
}
JNIEXPORT jint JNICALL JNI_METHOD(haptic)(JNIEnv *env, jclass cls) { return nxhost_companion_haptic(); }
JNIEXPORT jlong JNICALL JNI_METHOD(size)(JNIEnv *env, jclass cls) { return (jlong)nxhost_companion_frame_size(); }
JNIEXPORT jboolean JNICALL JNI_METHOD(frame)(JNIEnv *env, jclass cls, jobject buffer, jint w, jint h, jboolean refresh) {
    jlong capacity = (*env)->GetDirectBufferCapacity(env, buffer);
    return capacity > 0 && nxhost_companion_frame((*env)->GetDirectBufferAddress(env, buffer), (size_t)capacity, w, h, refresh);
}
