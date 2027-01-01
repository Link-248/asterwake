#include "vka.h"
#define vka_shader_img_ok(...) 1
#define vka_prepare_mesh_pipeline unused_mesh_pipeline
#define now_ns() 0
#include "compute_host.h"
pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t g_busy_cv = PTHREAD_COND_INITIALIZER;
