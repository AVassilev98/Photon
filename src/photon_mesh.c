#include "photon/photon_mesh.h"
#include "assimp/material.h"
#include "assimp/types.h"
#include "foundation/threadpool.h"
#include "foundation/vec.h"
#include "photon/photon_device.h"
#include "photon/photon_error.h"
#include "photon/photon_log.h"
#include "photon/photon_status.h"
#include <assimp/cimport.h>
#include <assimp/scene.h>
#include <assimp/postprocess.h>
#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__
#include <sys/_pthread/_pthread_mutex_t.h>
#else
#include <pthread.h>
#endif
#include <vulkan/vulkan_core.h>
#include "photon_ktx2.h"
#include "photon_mesh_file.h"

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

PhStatus ph_render_object_create(PhRenderObjectCreateInfo createInfo, PhRenderObject *out)
{
    *out = (PhRenderObject){
        .mesh = createInfo.mesh,
        .pipeline = createInfo.pipeline
    };

    return PH_SUCCESS;
}

PhStatus ph_mesh_create(PhDeviceHandle hDevice, PhVertexSpan vertices, PhIndexSpan indices, PhMesh *out)
{
    PhBuffer vertexBuffer;
    PhBuffer indexBuffer;

    PH_CHECK(PH_LOG_ERROR,
        ph_device_buffer_create(hDevice, PH_QUEUE_TYPE_GRAPHICS_BIT | PH_QUEUE_TYPE_TRANSFER_BIT, vertices.len * sizeof(PhVertex),
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VK_SHARING_MODE_EXCLUSIVE, &vertexBuffer, 0));
    PH_CHECK(PH_LOG_ERROR,
        ph_device_buffer_upload(hDevice, vertices.ptr, vertices.len * sizeof(PhVertex), vertexBuffer));

    PH_CHECK(PH_LOG_ERROR,
        ph_device_buffer_create(hDevice, PH_QUEUE_TYPE_GRAPHICS_BIT | PH_QUEUE_TYPE_TRANSFER_BIT, indices.len * sizeof(uint32_t),
        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VK_SHARING_MODE_EXCLUSIVE, &indexBuffer, 0));
    PH_CHECK(PH_LOG_ERROR,
        ph_device_buffer_upload(hDevice, indices.ptr, indices.len * sizeof(uint32_t), indexBuffer));


    out->vertices        = vertices;
    out->gpuVertexBuffer = vertexBuffer;
    out->indices         = indices;
    out->gpuIndexBuffer  = indexBuffer;

    return PH_SUCCESS;
}

typedef struct MmapImage
{
    void   *data;
    size_t  size;
} MmapImage;

static MmapImage mmapFile(const char *path, bool quietIfMissing)
{
    MmapImage result = { .data = NULL, .size = 0 };

    int fd = open(path, O_RDONLY);
    if (fd < 0)
    {
        if (!quietIfMissing)
            PH_LOG_WARN("Failed to open texture file: %s", path);
        return result;
    }

    struct stat st;
    if (fstat(fd, &st) < 0)
    {
        PH_LOG_WARN("Failed to stat texture file: %s", path);
        close(fd);
        return result;
    }

    void *mapped = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);

    if (mapped == MAP_FAILED)
    {
        PH_LOG_WARN("Failed to mmap texture file: %s", path);
        return result;
    }

    madvise(mapped, (size_t)st.st_size, MADV_WILLNEED);

    result.data = mapped;
    result.size = (size_t)st.st_size;
    return result;
}

typedef struct TextureLoadParams
{
    PhMaterial      *material;
    PhDeviceHandle  hDevice;
    char            path[512];
    unsigned        textureType;
    pthread_mutex_t *texVecMutex;
} TextureLoadParams;
FDN_VEC_DEFINE(TextureLoadParams, TextureLoadParamVec);

static void _texture_store(TextureLoadParams *params, const PhTextureCreateInfo *pTexInfo)
{
    PhTexture texture = { 0 };
    pthread_mutex_lock(params->texVecMutex);
    PhStatus texStatus = ph_device_texture_create(params->hDevice, (PhTextureCreateInfo *)pTexInfo, &texture);
    if (texStatus == PH_SUCCESS)
    {
        params->material->textureHandles[params->textureType] = params->material->textures.len;
        MatTexVec_push(&params->material->textures, texture);
    }
    pthread_mutex_unlock(params->texVecMutex);
}

static bool _sibling_path(const char *path, const char *ext, char *out, size_t outSize)
{
    const char *dot   = strrchr(path, '.');
    const char *slash = strrchr(path, '/');
    if (!dot || (slash && dot < slash))
        return false;
    int n = snprintf(out, outSize, "%.*s%s", (int)(dot - path), path, ext);
    return n > 0 && (size_t)n < outSize;
}

static bool _texture_type_is_color(unsigned type)
{
    return type == aiTextureType_DIFFUSE || type == aiTextureType_BASE_COLOR || type == aiTextureType_EMISSIVE;
}

/* sRGB and linear variants of a format hold identical bits, so the material's use of
 * a texture decides how it's decoded, whatever its file was tagged with. */
static VkFormat _texture_format_for_type(VkFormat format, unsigned type)
{
    bool color = _texture_type_is_color(type);
    switch (format)
    {
        case VK_FORMAT_BC7_UNORM_BLOCK:
        case VK_FORMAT_BC7_SRGB_BLOCK:
            return color ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK;
        case VK_FORMAT_R8G8B8A8_UNORM:
        case VK_FORMAT_R8G8B8A8_SRGB:
            return color ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        default:
            return format;
    }
}

static bool _texture_load_ktx2(TextureLoadParams *params)
{
    char ktxPath[sizeof(params->path) + 8];
    if (!_sibling_path(params->path, ".ktx2", ktxPath, sizeof(ktxPath)))
        return false;

    MmapImage file = mmapFile(ktxPath, true);
    if (!file.data)
        return false;

    bool        ok    = false;
    const char *error = NULL;
    PhKtx2Image image;
    if (!ph_ktx2_parse(file.data, file.size, &image, &error))
    {
        PH_LOG_WARN("Can't use %s: %s", ktxPath, error);
    }
    else if ((image.format == VK_FORMAT_BC7_SRGB_BLOCK || image.format == VK_FORMAT_BC7_UNORM_BLOCK) &&
             !ph_device_supports_bc(params->hDevice))
    {
        PH_LOG_WARN("Can't use %s: the device has no BC texture support", ktxPath);
    }
    else
    {
        PhTextureCreateInfo texInfo = {
            .format        = _texture_format_for_type(image.format, params->textureType),
            .data          = (void *)image.data,
            .width         = image.width,
            .height        = image.height,
            .levelCount    = image.levelCount,
            .pLevelOffsets = image.levelOffsets,
            .dataSize      = image.dataSize,
        };
        _texture_store(params, &texInfo);
        ok = true;
    }

    munmap(file.data, file.size);
    return ok;
}

static void _texture_load_png(TextureLoadParams *params)
{
    int w, h, channels;

    MmapImage img = mmapFile(params->path, false);
    if (!img.data)
    {
        PH_LOG_WARN("Failed to load texture: %s", params->path);
        return;
    }

    stbi_uc *pixels = stbi_load_from_memory(img.data, (int)img.size, &w, &h, &channels, 4);
    munmap(img.data, img.size);

    if (!pixels)
    {
        PH_LOG_WARN("Failed to decode texture: %s", params->path);
        return;
    }

    PhTextureCreateInfo texInfo = {
        .format   = _texture_format_for_type(VK_FORMAT_R8G8B8A8_UNORM, params->textureType),
        .data     = pixels,
        .width    = (uint32_t)w,
        .height   = (uint32_t)h,
        .elemSize = 4,
    };
    _texture_store(params, &texInfo);
    stbi_image_free(pixels);
}

static void _texture_data_load(void *data)
{
    TextureLoadParams *params = (TextureLoadParams *)data;

    if (!_texture_load_ktx2(params))
        _texture_load_png(params);
}

static PhStatus _mesh_create_from_view(PhDeviceHandle hDevice, const PhMeshFileView *view, const char *meshPath, PhMesh *out)
{
    const PhMeshFileHeader *h = view->header;

    PH_LOG_INFO("Loading %s: %u submeshes, %u vertices, %u indices, %u materials",
                meshPath, h->subMeshCount, h->vertexCount, h->indexCount, h->materialCount);

    PhMaterial *materials = calloc(h->materialCount ? h->materialCount : 1, sizeof(PhMaterial));
    if (!materials)
        return PH_ERR_OUT_OF_MEMORY;
    for (uint32_t i = 0; i < h->materialCount; i++)
    {
        const PhMeshFileMaterial *src = &view->materials[i];
        MatTexVec_init(&materials[i].textures);
        for (uint32_t t = 0; t < AI_TEXTURE_TYPE_MAX; t++)
            materials[i].textureHandles[t] = PH_MATERIAL_NO_TEXTURE;
        memcpy(materials[i].baseColorFactor, src->baseColorFactor, sizeof(src->baseColorFactor));
        materials[i].metallicFactor  = src->metallicFactor;
        materials[i].roughnessFactor = src->roughnessFactor;
        materials[i].alphaMode       = (PhAlphaMode)src->alphaMode;
        materials[i].alphaCutoff     = src->alphaCutoff;
        materials[i].doubleSided     = src->doubleSided != 0;
        const char *name             = ph_mesh_file_string(view, src->name);
        materials[i].name            = name ? strdup(name) : NULL;
    }

    /* assimp lists one glTF texture under several types (base colour as DIFFUSE and
     * BASE_COLOR, metallic-roughness under three). Load each path once per material
     * and point the other types at it. */
    uint32_t (*aliasOf)[AI_TEXTURE_TYPE_MAX] = malloc(sizeof(*aliasOf) * (h->materialCount ? h->materialCount : 1));
    if (!aliasOf)
    {
        free(materials);
        return PH_ERR_OUT_OF_MEMORY;
    }

    const char *lastSlash = strrchr(meshPath, '/');
    size_t      dirLen    = lastSlash ? (size_t)(lastSlash - meshPath + 1) : 0;

    FdnThreadPool       threadPool;
    TextureLoadParamVec paramVec;
    pthread_mutex_t     texVecMutex = PTHREAD_MUTEX_INITIALIZER;
    long                nprocs      = sysconf(_SC_NPROCESSORS_ONLN);
    fdn_threadpool_init(&threadPool, nprocs > 0 ? (size_t)nprocs : 4);
    TextureLoadParamVec_init(&paramVec);
    TextureLoadParamVec_reserve(&paramVec, (size_t)h->materialCount * AI_TEXTURE_TYPE_MAX);

    for (uint32_t i = 0; i < h->materialCount; i++)
    {
        const PhMeshFileMaterial *mat     = &view->materials[i];
        const char               *matName = ph_mesh_file_string(view, mat->name);
        for (uint32_t t = 0; t < AI_TEXTURE_TYPE_MAX; t++)
        {
            aliasOf[i][t] = t;
            const char *texPath = ph_mesh_file_string(view, mat->texturePaths[t]);
            if (!texPath)
                continue;

            for (uint32_t prev = 0; prev < t; prev++)
            {
                const char *prevPath = ph_mesh_file_string(view, mat->texturePaths[prev]);
                if (prevPath && strcmp(prevPath, texPath) == 0)
                {
                    aliasOf[i][t] = prev;
                    break;
                }
            }
            if (aliasOf[i][t] != t)
                continue;

            PH_LOG_INFO("\t Found %s texture for material: %s", aiTextureTypeToString(t), matName ? matName : "");

            TextureLoadParams loadParams = {
                .textureType = t,
                .hDevice     = hDevice,
                .material    = &materials[i],
                .texVecMutex = &texVecMutex,
            };
            snprintf(loadParams.path, sizeof(loadParams.path), "%.*s%s", (int)dirLen, meshPath, texPath);

            TextureLoadParamVec_push(&paramVec, loadParams);
            fdn_threadpool_submit(&threadPool, _texture_data_load, &paramVec.data[paramVec.len - 1]);
        }
    }

    fdn_threadpool_wait(&threadPool);
    fdn_threadpool_free(&threadPool);
    TextureLoadParamVec_free(&paramVec);

    for (uint32_t i = 0; i < h->materialCount; i++)
        for (uint32_t t = 0; t < AI_TEXTURE_TYPE_MAX; t++)
            if (aliasOf[i][t] != t)
                materials[i].textureHandles[t] = materials[i].textureHandles[aliasOf[i][t]];
    free(aliasOf);

    MaterialVec_init(&out->materials);
    MaterialVec_reserve(&out->materials, h->materialCount);
    for (uint32_t i = 0; i < h->materialCount; i++)
        MaterialVec_push(&out->materials, materials[i]);
    free(materials);

    PhSubMeshVec_init(&out->subMeshes);
    PhSubMeshVec_reserve(&out->subMeshes, h->subMeshCount);
    for (uint32_t s = 0; s < h->subMeshCount; s++)
    {
        const PhMeshFileSubMesh *sub = &view->subMeshes[s];
        PhSubMesh dst = {
            .numIndices     = sub->lods[0].indexCount,
            .indicesHandle  = sub->lods[0].indexOffset,
            .materialHandle = sub->materialIndex,
            .lodCount       = sub->lodCount,
            .boundsMin      = { sub->boundsMin[0], sub->boundsMin[1], sub->boundsMin[2] },
            .boundsMax      = { sub->boundsMax[0], sub->boundsMax[1], sub->boundsMax[2] },
        };
        for (uint32_t l = 0; l < sub->lodCount; l++)
            dst.lods[l] = (PhSubMeshLod){
                .indexOffset = sub->lods[l].indexOffset,
                .indexCount  = sub->lods[l].indexCount,
                .error       = sub->lods[l].error,
            };
        PhSubMeshVec_push(&out->subMeshes, dst);
    }

    PhLightVec_init(&out->lights);
    PhLightVec_reserve(&out->lights, h->lightCount);
    for (uint32_t l = 0; l < h->lightCount; l++)
    {
        const PhMeshFileLight *src  = &view->lights[l];
        const char            *name = ph_mesh_file_string(view, src->name);
        PhLight light = {
            .name      = name ? strdup(name) : NULL,
            .type      = (PhLightType)src->type,
            .position  = { src->position[0], src->position[1], src->position[2] },
            .direction = { src->direction[0], src->direction[1], src->direction[2] },
            .color     = { src->color[0], src->color[1], src->color[2] },
        };
        PhLightVec_push(&out->lights, light);
    }

    glm_vec3_copy((float *)view->vertices[0].position, out->boundsMin);
    glm_vec3_copy((float *)view->vertices[0].position, out->boundsMax);
    for (uint32_t v = 1; v < h->vertexCount; v++)
    {
        glm_vec3_minv(out->boundsMin, (float *)view->vertices[v].position, out->boundsMin);
        glm_vec3_maxv(out->boundsMax, (float *)view->vertices[v].position, out->boundsMax);
    }

    PhVertexSpan vertSpan = PhVertexSpan_from((PhVertex *)view->vertices, h->vertexCount);
    PhIndexSpan  idxSpan  = PhIndexSpan_from((uint32_t *)view->indices, h->indexCount);
    PhStatus     status   = ph_mesh_create(hDevice, vertSpan, idxSpan, out);

    out->vertices = PhVertexSpan_from(NULL, 0);
    out->indices  = PhIndexSpan_from(NULL, 0);
    return status;
}

PhStatus ph_mesh_create_from_file(PhDeviceHandle hDevice, const char *path, PhMesh *out)
{
    PH_NULL_CHECK(PH_LOG_ERROR, path);
    PH_NULL_CHECK(PH_LOG_ERROR, out);

    char bakedPath[1024];
    if (_sibling_path(path, ".phmesh", bakedPath, sizeof(bakedPath)))
    {
        MmapImage file = mmapFile(bakedPath, true);
        if (file.data)
        {
            PhMeshFileView view;
            const char    *error = NULL;
            if (ph_mesh_file_validate(file.data, file.size, &view, &error))
            {
                PH_LOG_INFO("Loading baked mesh %s", bakedPath);
                PhStatus status = _mesh_create_from_view(hDevice, &view, bakedPath, out);
                munmap(file.data, file.size);
                return status;
            }
            PH_LOG_WARN("Can't use %s (%s); importing %s instead", bakedPath, error, path);
            munmap(file.data, file.size);
        }
    }

    void  *data = NULL;
    size_t size = 0;
    PH_CHECK(PH_LOG_ERROR, ph_mesh_file_build(path, &data, &size));

    PhMeshFileView view;
    const char    *error  = NULL;
    PhStatus       status = PH_ERR_UNKNOWN;
    if (ph_mesh_file_validate(data, size, &view, &error))
        status = _mesh_create_from_view(hDevice, &view, path, out);
    else
        PH_LOG_ERROR("Imported %s, but the result is invalid: %s", path, error);

    free(data);
    return status;
}

PhStatus ph_mesh_bake(const char *srcPath, const char *outPath)
{
    PH_NULL_CHECK(PH_LOG_ERROR, srcPath);
    PH_NULL_CHECK(PH_LOG_ERROR, outPath);

    void  *data = NULL;
    size_t size = 0;
    PH_CHECK(PH_LOG_ERROR, ph_mesh_file_build(srcPath, &data, &size));

    char tmpPath[1024];
    int  n = snprintf(tmpPath, sizeof(tmpPath), "%s.tmp", outPath);
    PhStatus status = PH_SUCCESS;
    FILE    *f      = NULL;
    if (n <= 0 || (size_t)n >= sizeof(tmpPath))
    {
        PH_LOG_ERROR("Output path too long: %s", outPath);
        status = PH_ERR_INVALID_ARG;
    }
    else if (!(f = fopen(tmpPath, "wb")))
    {
        PH_LOG_ERROR("Can't write %s", tmpPath);
        status = PH_ERR_INVALID_ARG;
    }
    else
    {
        bool written = fwrite(data, 1, size, f) == size;
        bool closed  = fclose(f) == 0;
        if (!written || !closed || rename(tmpPath, outPath) != 0)
        {
            PH_LOG_ERROR("Failed writing %s", outPath);
            remove(tmpPath);
            status = PH_ERR_UNKNOWN;
        }
        else
        {
            PH_LOG_INFO("Baked %s (%zu bytes)", outPath, size);
        }
    }

    free(data);
    return status;
}