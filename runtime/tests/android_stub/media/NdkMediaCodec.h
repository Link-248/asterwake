// Just enough of the NDK header to compile runtime/input/input_android.c on the Mac (t_android_joypair.c); nothing here is called
#pragma once
typedef struct AMediaCodec AMediaCodec;
AMediaCodec *AMediaCodec_createDecoderByType(const char*); int AMediaCodec_getName(AMediaCodec*,char**); void AMediaCodec_releaseName(AMediaCodec*,char*); int AMediaCodec_delete(AMediaCodec*);
