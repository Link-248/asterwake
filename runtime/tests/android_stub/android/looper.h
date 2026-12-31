// Just enough of the NDK header to compile runtime/input/input_android.c on the Mac (t_android_joypair.c); nothing here is called
#pragma once
typedef struct ALooper ALooper;
#define ALOOPER_PREPARE_ALLOW_NON_CALLBACKS 1
ALooper *ALooper_prepare(int); int ALooper_pollOnce(int,int*,int*,void**); void ALooper_wake(ALooper*);
