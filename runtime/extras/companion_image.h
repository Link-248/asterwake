#pragma once
#include "aw_companion.h"

typedef struct companion_image companion_image;
companion_image *companion_image_open(const char *spec);
void companion_image_provider(companion_image *image, AwRtRomfs *out);
void companion_image_close(companion_image *image);
