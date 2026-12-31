// Just enough of the NDK header to compile runtime/input/input_android.c on the Mac (t_android_joypair.c); nothing here is called
#pragma once
#include <sys/types.h>
typedef struct ASensorManager ASensorManager; typedef struct ASensor ASensor; typedef struct ASensorEventQueue ASensorEventQueue;
typedef struct { int type; long long timestamp; union { float data[16]; union { float v[3]; struct { float x, y, z; }; } acceleration, vector; }; } ASensorEvent;
#define ASENSOR_TYPE_ACCELEROMETER 1
#define ASENSOR_TYPE_GYROSCOPE 4
ASensorManager *ASensorManager_getInstanceForPackage(const char*); const ASensor *ASensorManager_getDefaultSensor(ASensorManager*,int);
ASensorEventQueue *ASensorManager_createEventQueue(ASensorManager*,ALooper*,int,void*,void*);
int ASensorEventQueue_registerSensor(ASensorEventQueue*,const ASensor*,int,long long); int ASensorEventQueue_disableSensor(ASensorEventQueue*,const ASensor*);
ssize_t ASensorEventQueue_getEvents(ASensorEventQueue*,ASensorEvent*,size_t); int ASensorManager_destroyEventQueue(ASensorManager*,ASensorEventQueue*);
