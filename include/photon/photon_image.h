#pragma once

#include "photon/photon_status.h"
#include <stdint.h>

PhStatus ph_hdr_image_load(const char *path, float **ppRgba, uint32_t *pWidth, uint32_t *pHeight);
void     ph_hdr_image_free(float *pRgba);
