#pragma once

/* Minimal reader for KTX2 files holding GPU-ready data: a single 2D image
 * with its mip chain, no supercompression, in a format Photon can upload
 * as is (BC7 or RGBA8). No transcoding or decompression happens here.
 *
 * Spec: https://registry.khronos.org/KTX/specs/2.0/ktxspec.v2.html */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan_core.h>

#define PH_KTX2_MAX_LEVELS 32

typedef struct PhKtx2Image {
    VkFormat       format;
    uint32_t       width;
    uint32_t       height;
    uint32_t       levelCount;
    /* All levels lie in [data, data + dataSize), which points into the
     * buffer that was parsed. Level i (0 = largest) starts at
     * data + levelOffsets[i]. */
    const uint8_t *data;
    size_t         dataSize;
    uint64_t       levelOffsets[PH_KTX2_MAX_LEVELS];
} PhKtx2Image;

/* Parses and validates a KTX2 file held in memory. On success returns true
 * and fills *pOut, which refers into `file`. On failure returns false and
 * sets *pError to a short reason. */
bool ph_ktx2_parse(const void *file, size_t size, PhKtx2Image *pOut, const char **pError);
