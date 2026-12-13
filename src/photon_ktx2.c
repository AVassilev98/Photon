#include "photon_ktx2.h"

#include <string.h>

/* File layout (all fields little-endian, as on every platform Photon runs on):
 *
 *   0  identifier[12]
 *  12  vkFormat, typeSize, pixelWidth, pixelHeight, pixelDepth,
 *      layerCount, faceCount, levelCount, supercompressionScheme  (u32 each)
 *  48  dfdByteOffset, dfdByteLength, kvdByteOffset, kvdByteLength (u32 each)
 *  64  sgdByteOffset, sgdByteLength                               (u64 each)
 *  80  level index: levelCount x { byteOffset, byteLength,
 *                                  uncompressedByteLength }       (u64 each)
 *
 * Level 0 is the largest; offsets count from the start of the file. */

#define KTX2_HEADER_SIZE       80
#define KTX2_LEVEL_INDEX_ENTRY 24

static const uint8_t k_identifier[12] = {
    0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, '\r', '\n', 0x1A, '\n'
};

static uint32_t _read_u32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static uint64_t _read_u64(const uint8_t *p)
{
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

/* Byte size of one mip level, for the formats Photon uploads directly.
 * Returns 0 for any other format. */
static uint64_t _level_size(VkFormat format, uint32_t width, uint32_t height)
{
    switch (format)
    {
    case VK_FORMAT_BC7_SRGB_BLOCK:
    case VK_FORMAT_BC7_UNORM_BLOCK:
        /* 4x4 texel blocks of 16 bytes; partial blocks round up. */
        return (uint64_t)((width + 3) / 4) * ((height + 3) / 4) * 16;
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_R8G8B8A8_UNORM:
        return (uint64_t)width * height * 4;
    default:
        return 0;
    }
}

/* Alignment vkCmdCopyBufferToImage needs for buffer offsets: a multiple of
 * the texel block size and of 4. KTX2 requires writers to align levels to
 * the same. */
static uint64_t _level_alignment(VkFormat format)
{
    switch (format)
    {
    case VK_FORMAT_BC7_SRGB_BLOCK:
    case VK_FORMAT_BC7_UNORM_BLOCK:
        return 16;
    default:
        return 4;
    }
}

static uint32_t _max_levels(uint32_t width, uint32_t height)
{
    uint32_t largest = width > height ? width : height;
    uint32_t levels  = 1;
    while (largest > 1)
    {
        largest >>= 1;
        levels++;
    }
    return levels;
}

#define FAIL(msg) do { *pError = (msg); return false; } while (0)

bool ph_ktx2_parse(const void *file, size_t size, PhKtx2Image *pOut, const char **pError)
{
    const uint8_t *bytes = (const uint8_t *)file;

    if (size < KTX2_HEADER_SIZE || memcmp(bytes, k_identifier, sizeof(k_identifier)) != 0)
        FAIL("not a KTX2 file");

    VkFormat format      = (VkFormat)_read_u32(bytes + 12);
    uint32_t width       = _read_u32(bytes + 20);
    uint32_t height      = _read_u32(bytes + 24);
    uint32_t depth       = _read_u32(bytes + 28);
    uint32_t layerCount  = _read_u32(bytes + 32);
    uint32_t faceCount   = _read_u32(bytes + 36);
    uint32_t levelCount  = _read_u32(bytes + 40);
    uint32_t supercomp   = _read_u32(bytes + 44);

    if (format == VK_FORMAT_UNDEFINED)
        FAIL("needs transcoding (Basis/UASTC); convert it to BC7 at build time");
    if (_level_size(format, 1, 1) == 0)
        FAIL("unsupported vkFormat (want BC7 or R8G8B8A8)");
    if (supercomp != 0)
        FAIL("supercompressed (e.g. zstd); not supported");
    if (width == 0 || height == 0 || depth != 0 || layerCount > 1 || faceCount != 1)
        FAIL("not a single 2D image");
    if (levelCount == 0 || levelCount > PH_KTX2_MAX_LEVELS || levelCount > _max_levels(width, height))
        FAIL("bad level count");
    if (size < KTX2_HEADER_SIZE + (uint64_t)levelCount * KTX2_LEVEL_INDEX_ENTRY)
        FAIL("truncated level index");

    uint64_t align     = _level_alignment(format);
    uint64_t dataStart = UINT64_MAX;
    uint64_t dataEnd   = 0;
    uint64_t offsets[PH_KTX2_MAX_LEVELS];

    for (uint32_t level = 0; level < levelCount; level++)
    {
        const uint8_t *entry  = bytes + KTX2_HEADER_SIZE + (size_t)level * KTX2_LEVEL_INDEX_ENTRY;
        uint64_t       offset = _read_u64(entry);
        uint64_t       length = _read_u64(entry + 8);

        uint32_t w = width  >> level ? width  >> level : 1;
        uint32_t h = height >> level ? height >> level : 1;
        if (length != _level_size(format, w, h))
            FAIL("level size does not match its dimensions");
        if (offset > size || length > size - offset)
            FAIL("level data runs past the end of the file");
        if (offset % align != 0)
            FAIL("misaligned level data");

        offsets[level] = offset;
        if (offset < dataStart)
            dataStart = offset;
        if (offset + length > dataEnd)
            dataEnd = offset + length;
    }

    /* The upload path copies at most 4 GiB in one go. Every level offset is
     * a multiple of `align`, so offsets relative to dataStart are too. */
    if (dataEnd - dataStart > UINT32_MAX)
        FAIL("image data too large");

    pOut->format     = format;
    pOut->width      = width;
    pOut->height     = height;
    pOut->levelCount = levelCount;
    pOut->data       = bytes + dataStart;
    pOut->dataSize   = (size_t)(dataEnd - dataStart);
    for (uint32_t level = 0; level < levelCount; level++)
        pOut->levelOffsets[level] = offsets[level] - dataStart;

    *pError = NULL;
    return true;
}
