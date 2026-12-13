#include "photon_mesh_file.h"

#include "photon/photon_log.h"
#include <assimp/GltfMaterial.h>
#include <assimp/cimport.h>
#include <assimp/material.h>
#include <assimp/postprocess.h>
#include <assimp/scene.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const char k_magic[8] = { 'P', 'H', 'M', 'E', 'S', 'H', 0, 0 };

/* Post-processing applied when importing. Part of the baked format: changing
 * it changes the output, so bump PH_MESH_FILE_VERSION with it. */
#define PH_MESH_IMPORT_FLAGS (aiProcess_Triangulate | aiProcess_GenNormals | aiProcess_FlipUVs | \
                              aiProcess_CalcTangentSpace | aiProcess_JoinIdenticalVertices | \
                              aiProcess_PreTransformVertices)

static uint64_t _align16(uint64_t x)
{
    return (x + 15) & ~(uint64_t)15;
}

/* Tangent with bitangent sign in w. Falls back to any vector perpendicular to
 * the normal where assimp couldn't derive one (no UVs, degenerate UVs). */
static void _tangent_write(const struct aiMesh *aimesh, unsigned v, const vec3 n, vec4 out)
{
    if (aimesh->mTangents && aimesh->mBitangents)
    {
        vec3 t = { aimesh->mTangents[v].x, aimesh->mTangents[v].y, aimesh->mTangents[v].z };
        vec3 b = { aimesh->mBitangents[v].x, aimesh->mBitangents[v].y, aimesh->mBitangents[v].z };
        float len = glm_vec3_norm(t);
        if (isfinite(len) && len > 1e-6f && isfinite(glm_vec3_norm(b)))
        {
            vec3 nxt;
            glm_vec3_cross((float *)n, t, nxt);
            glm_vec3_scale(t, 1.0f / len, out);
            out[3] = glm_vec3_dot(nxt, b) < 0.0f ? -1.0f : 1.0f;
            return;
        }
    }

    vec3 axis = { 1.0f, 0.0f, 0.0f };
    if (fabsf(n[0]) > 0.9f)
        glm_vec3_copy((vec3){ 0.0f, 1.0f, 0.0f }, axis);
    vec3 t;
    glm_vec3_cross(axis, (float *)n, t);
    glm_vec3_normalize(t);
    glm_vec3_copy(t, out);
    out[3] = 1.0f;
}

/* ---- Validation ---------------------------------------------------------- */

static bool _section_ok(uint64_t offset, uint64_t count, uint64_t elemSize, size_t size)
{
    /* count < 2^32 and elemSize is small, so count * elemSize can't overflow. */
    return offset % 16 == 0 && offset <= size && count * elemSize <= size - offset;
}

static bool _string_ok(const PhMeshFileHeader *h, uint32_t offset)
{
    return offset == PH_MESH_FILE_NO_STRING || offset < h->stringsSize;
}

#define FAIL(msg) do { *pError = (msg); return false; } while (0)

bool ph_mesh_file_validate(const void *data, size_t size, PhMeshFileView *pView, const char **pError)
{
    const uint8_t          *bytes = (const uint8_t *)data;
    const PhMeshFileHeader *h     = (const PhMeshFileHeader *)data;

    if (size < sizeof(*h) || memcmp(h->magic, k_magic, sizeof(k_magic)) != 0)
        FAIL("not a Photon mesh file");
    if (h->version != PH_MESH_FILE_VERSION)
        FAIL("baked by a different version of Photon; re-bake it");
    if (h->headerSize != sizeof(*h) || h->vertexStride != sizeof(PhVertex) ||
        h->textureTypeCount != AI_TEXTURE_TYPE_MAX)
        FAIL("layout does not match this build of Photon; re-bake it");
    if (h->vertexCount == 0 || h->indexCount == 0)
        FAIL("empty mesh");

    if (!_section_ok(h->verticesOffset,  h->vertexCount,   sizeof(PhVertex),           size) ||
        !_section_ok(h->indicesOffset,   h->indexCount,    sizeof(uint32_t),           size) ||
        !_section_ok(h->subMeshesOffset, h->subMeshCount,  sizeof(PhMeshFileSubMesh),  size) ||
        !_section_ok(h->materialsOffset, h->materialCount, sizeof(PhMeshFileMaterial), size) ||
        !_section_ok(h->lightsOffset,    h->lightCount,    sizeof(PhMeshFileLight),    size) ||
        !_section_ok(h->stringsOffset,   h->stringsSize,   1,                          size))
        FAIL("a section runs past the end of the file");

    PhMeshFileView view = {
        .header    = h,
        .vertices  = (const PhVertex *)(bytes + h->verticesOffset),
        .indices   = (const uint32_t *)(bytes + h->indicesOffset),
        .subMeshes = (const PhMeshFileSubMesh *)(bytes + h->subMeshesOffset),
        .materials = (const PhMeshFileMaterial *)(bytes + h->materialsOffset),
        .lights    = (const PhMeshFileLight *)(bytes + h->lightsOffset),
        .strings   = (const char *)(bytes + h->stringsOffset),
    };

    if (h->stringsSize > 0 && view.strings[h->stringsSize - 1] != '\0')
        FAIL("string block is not NUL-terminated");

    for (uint32_t i = 0; i < h->indexCount; i++)
        if (view.indices[i] >= h->vertexCount)
            FAIL("index out of range");

    for (uint32_t s = 0; s < h->subMeshCount; s++)
    {
        const PhMeshFileSubMesh *sub = &view.subMeshes[s];
        if (sub->indexOffset > h->indexCount || sub->indexCount > h->indexCount - sub->indexOffset)
            FAIL("submesh index range out of bounds");
        if (sub->materialIndex >= h->materialCount)
            FAIL("submesh material out of range");
    }

    for (uint32_t m = 0; m < h->materialCount; m++)
    {
        const PhMeshFileMaterial *mat = &view.materials[m];
        if (!_string_ok(h, mat->name))
            FAIL("material name out of range");
        if (mat->alphaMode > PH_ALPHA_MODE_BLEND)
            FAIL("unknown alpha mode");
        for (uint32_t t = 0; t < AI_TEXTURE_TYPE_MAX; t++)
            if (!_string_ok(h, mat->texturePaths[t]))
                FAIL("texture path out of range");
    }

    for (uint32_t l = 0; l < h->lightCount; l++)
    {
        if (!_string_ok(h, view.lights[l].name))
            FAIL("light name out of range");
        if (view.lights[l].type > PH_LIGHT_TYPE_SPOT)
            FAIL("unknown light type");
    }

    *pView  = view;
    *pError = NULL;
    return true;
}

const char *ph_mesh_file_string(const PhMeshFileView *pView, uint32_t offset)
{
    return offset == PH_MESH_FILE_NO_STRING ? NULL : pView->strings + offset;
}


typedef struct StringBlock {
    char  *data;
    size_t len;
    size_t cap;
} StringBlock;

static uint32_t _string_add(StringBlock *b, const char *s)
{
    size_t n = strlen(s) + 1;
    if (b->len + n > UINT32_MAX - 1)
        return PH_MESH_FILE_NO_STRING;
    if (b->len + n > b->cap)
    {
        size_t cap  = b->cap ? b->cap * 2 : 4096;
        while (cap < b->len + n)
            cap *= 2;
        char *data = realloc(b->data, cap);
        if (!data)
            return PH_MESH_FILE_NO_STRING;
        b->data = data;
        b->cap  = cap;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    return (uint32_t)(b->len - n);
}

/* Builds the file from a post-processed scene. lightNames holds each light's name from
 * before post-processing, as PreTransformVertices renames lights to light_<index>. */
static PhStatus _mesh_file_build_scene(const struct aiScene *scene, const struct aiString *lightNames,
                                       const char *srcPath, void **ppData, size_t *pSize)
{
    if (scene->mNumMeshes == 0)
    {
        PH_LOG_ERROR("%s has no meshes", srcPath);
        return PH_ERR_INVALID_ARG;
    }

    uint64_t vertexCount = 0;
    uint64_t indexCount  = 0;
    for (unsigned m = 0; m < scene->mNumMeshes; m++)
    {
        const struct aiMesh *aimesh = scene->mMeshes[m];
        vertexCount += aimesh->mNumVertices;
        for (unsigned f = 0; f < aimesh->mNumFaces; f++)
            indexCount += aimesh->mFaces[f].mNumIndices;
    }
    if (vertexCount == 0 || indexCount == 0 || vertexCount > UINT32_MAX || indexCount > UINT32_MAX)
    {
        PH_LOG_ERROR("%s: unsupported mesh size (%llu vertices, %llu indices)", srcPath,
                     (unsigned long long)vertexCount, (unsigned long long)indexCount);
        return PH_ERR_INVALID_ARG;
    }

    PH_LOG_INFO("Imported %s: %u meshes, %llu vertices, %llu indices, %u materials", srcPath,
                scene->mNumMeshes, (unsigned long long)vertexCount, (unsigned long long)indexCount,
                scene->mNumMaterials);

    /* Strings first: their total size decides the file size. */
    StringBlock strings = { 0 };
    PhMeshFileMaterial *materials = calloc(scene->mNumMaterials ? scene->mNumMaterials : 1, sizeof(*materials));
    if (!materials)
    {
        return PH_ERR_OUT_OF_MEMORY;
    }
    bool stringsOk = true;
    for (uint32_t i = 0; i < scene->mNumMaterials && stringsOk; i++)
    {
        const struct aiMaterial *mat = scene->mMaterials[i];
        struct aiString name;
        materials[i].name = aiGetMaterialString(mat, AI_MATKEY_NAME, &name) == aiReturn_SUCCESS
            ? _string_add(&strings, name.data) : PH_MESH_FILE_NO_STRING;

        struct aiColor4D baseColor;
        if (aiGetMaterialColor(mat, AI_MATKEY_BASE_COLOR, &baseColor) != aiReturn_SUCCESS)
            baseColor = (struct aiColor4D){ 1.0f, 1.0f, 1.0f, 1.0f };
        materials[i].baseColorFactor[0] = baseColor.r;
        materials[i].baseColorFactor[1] = baseColor.g;
        materials[i].baseColorFactor[2] = baseColor.b;
        materials[i].baseColorFactor[3] = baseColor.a;
        if (aiGetMaterialFloat(mat, AI_MATKEY_METALLIC_FACTOR, &materials[i].metallicFactor) != aiReturn_SUCCESS)
            materials[i].metallicFactor = 1.0f;
        if (aiGetMaterialFloat(mat, AI_MATKEY_ROUGHNESS_FACTOR, &materials[i].roughnessFactor) != aiReturn_SUCCESS)
            materials[i].roughnessFactor = 1.0f;

        /* glTF alpha mode; other formats only have an opacity value. */
        struct aiString alphaMode;
        float           opacity = 1.0f;
        materials[i].alphaMode = PH_ALPHA_MODE_OPAQUE;
        if (aiGetMaterialString(mat, AI_MATKEY_GLTF_ALPHAMODE, &alphaMode) == aiReturn_SUCCESS)
        {
            if (strcmp(alphaMode.data, "MASK") == 0)
                materials[i].alphaMode = PH_ALPHA_MODE_MASK;
            else if (strcmp(alphaMode.data, "BLEND") == 0)
                materials[i].alphaMode = PH_ALPHA_MODE_BLEND;
        }
        else if (aiGetMaterialFloat(mat, AI_MATKEY_OPACITY, &opacity) == aiReturn_SUCCESS && opacity < 1.0f)
        {
            materials[i].alphaMode = PH_ALPHA_MODE_BLEND;
        }
        if (aiGetMaterialFloat(mat, AI_MATKEY_GLTF_ALPHACUTOFF, &materials[i].alphaCutoff) != aiReturn_SUCCESS)
            materials[i].alphaCutoff = 0.5f;
        int twoSided = 0;
        materials[i].doubleSided = aiGetMaterialInteger(mat, AI_MATKEY_TWOSIDED, &twoSided) == aiReturn_SUCCESS && twoSided;

        for (uint32_t t = 0; t < AI_TEXTURE_TYPE_MAX; t++)
        {
            struct aiString texPath;
            materials[i].texturePaths[t] = PH_MESH_FILE_NO_STRING;
            if (aiGetMaterialTexture(mat, t, 0, &texPath, NULL, NULL, NULL, NULL, NULL, NULL) != aiReturn_SUCCESS)
                continue;
            materials[i].texturePaths[t] = _string_add(&strings, texPath.data);
            stringsOk = materials[i].texturePaths[t] != PH_MESH_FILE_NO_STRING;
        }
    }

    /* Lights. PreTransformVertices has already moved them into world space. */
    PhMeshFileLight *lights     = calloc(scene->mNumLights ? scene->mNumLights : 1, sizeof(*lights));
    uint32_t         lightCount = 0;
    stringsOk = stringsOk && lights != NULL;
    for (uint32_t i = 0; i < scene->mNumLights && stringsOk; i++)
    {
        const struct aiLight *src = scene->mLights[i];
        PhMeshFileLight      *dst = &lights[lightCount];
        switch (src->mType)
        {
            case aiLightSource_DIRECTIONAL: dst->type = PH_LIGHT_TYPE_DIRECTIONAL; break;
            case aiLightSource_POINT:       dst->type = PH_LIGHT_TYPE_POINT;       break;
            case aiLightSource_SPOT:        dst->type = PH_LIGHT_TYPE_SPOT;        break;
            default: continue;
        }
        const struct aiString *name = &lightNames[i];
        dst->name         = name->length ? _string_add(&strings, name->data) : PH_MESH_FILE_NO_STRING;
        stringsOk         = !name->length || dst->name != PH_MESH_FILE_NO_STRING;
        dst->position[0]  = src->mPosition.x;
        dst->position[1]  = src->mPosition.y;
        dst->position[2]  = src->mPosition.z;
        dst->direction[0] = src->mDirection.x;
        dst->direction[1] = src->mDirection.y;
        dst->direction[2] = src->mDirection.z;
        dst->color[0]     = src->mColorDiffuse.r;
        dst->color[1]     = src->mColorDiffuse.g;
        dst->color[2]     = src->mColorDiffuse.b;
        lightCount++;
    }

    if (!stringsOk)
    {
        free(lights);
        free(materials);
        free(strings.data);
        return PH_ERR_OUT_OF_MEMORY;
    }

    PhMeshFileHeader h = {
        .version          = PH_MESH_FILE_VERSION,
        .headerSize       = sizeof(PhMeshFileHeader),
        .vertexStride     = sizeof(PhVertex),
        .textureTypeCount = AI_TEXTURE_TYPE_MAX,
        .vertexCount      = (uint32_t)vertexCount,
        .indexCount       = (uint32_t)indexCount,
        .subMeshCount     = scene->mNumMeshes,
        .materialCount    = scene->mNumMaterials,
        .lightCount       = lightCount,
        .stringsSize      = strings.len,
    };
    memcpy(h.magic, k_magic, sizeof(k_magic));
    h.verticesOffset  = _align16(sizeof(h));
    h.indicesOffset   = _align16(h.verticesOffset  + vertexCount * sizeof(PhVertex));
    h.subMeshesOffset = _align16(h.indicesOffset   + indexCount * sizeof(uint32_t));
    h.materialsOffset = _align16(h.subMeshesOffset + (uint64_t)h.subMeshCount * sizeof(PhMeshFileSubMesh));
    h.lightsOffset    = _align16(h.materialsOffset + (uint64_t)h.materialCount * sizeof(PhMeshFileMaterial));
    h.stringsOffset   = _align16(h.lightsOffset    + (uint64_t)h.lightCount * sizeof(PhMeshFileLight));
    uint64_t size     = h.stringsOffset + h.stringsSize;

    uint8_t *data = calloc(1, size);
    if (!data)
    {
        free(lights);
        free(materials);
        free(strings.data);
        return PH_ERR_OUT_OF_MEMORY;
    }

    memcpy(data, &h, sizeof(h));
    memcpy(data + h.materialsOffset, materials, (size_t)h.materialCount * sizeof(PhMeshFileMaterial));
    memcpy(data + h.lightsOffset, lights, (size_t)h.lightCount * sizeof(PhMeshFileLight));
    free(lights);
    if (strings.len)
        memcpy(data + h.stringsOffset, strings.data, strings.len);
    free(materials);
    free(strings.data);

    PhVertex          *vertices  = (PhVertex *)(data + h.verticesOffset);
    uint32_t          *indices   = (uint32_t *)(data + h.indicesOffset);
    PhMeshFileSubMesh *subMeshes = (PhMeshFileSubMesh *)(data + h.subMeshesOffset);

    uint32_t vertOff = 0;
    uint32_t idxOff  = 0;
    for (unsigned m = 0; m < scene->mNumMeshes; m++)
    {
        const struct aiMesh *aimesh = scene->mMeshes[m];
        subMeshes[m].indexOffset   = idxOff;
        subMeshes[m].materialIndex = aimesh->mMaterialIndex;
        for (int c = 0; c < 3; c++)
        {
            subMeshes[m].boundsMin[c] = aimesh->mNumVertices ? FLT_MAX : 0.0f;
            subMeshes[m].boundsMax[c] = aimesh->mNumVertices ? -FLT_MAX : 0.0f;
        }

        /* Unset normals and UVs stay zero from calloc. */
        for (unsigned v = 0; v < aimesh->mNumVertices; v++)
        {
            PhVertex *dst = &vertices[vertOff + v];
            dst->position[0] = aimesh->mVertices[v].x;
            dst->position[1] = aimesh->mVertices[v].y;
            dst->position[2] = aimesh->mVertices[v].z;
            for (int c = 0; c < 3; c++)
            {
                subMeshes[m].boundsMin[c] = fminf(subMeshes[m].boundsMin[c], dst->position[c]);
                subMeshes[m].boundsMax[c] = fmaxf(subMeshes[m].boundsMax[c], dst->position[c]);
            }
            if (aimesh->mNormals)
            {
                dst->normal[0] = aimesh->mNormals[v].x;
                dst->normal[1] = aimesh->mNormals[v].y;
                dst->normal[2] = aimesh->mNormals[v].z;
            }
            if (aimesh->mTextureCoords[0])
            {
                dst->texCoord[0] = aimesh->mTextureCoords[0][v].x;
                dst->texCoord[1] = aimesh->mTextureCoords[0][v].y;
            }
            _tangent_write(aimesh, v, dst->normal, dst->tangent);
        }

        for (unsigned f = 0; f < aimesh->mNumFaces; f++)
        {
            const struct aiFace *face = &aimesh->mFaces[f];
            for (unsigned i = 0; i < face->mNumIndices; i++)
                indices[idxOff++] = vertOff + face->mIndices[i];
        }
        subMeshes[m].indexCount = idxOff - subMeshes[m].indexOffset;
        vertOff += aimesh->mNumVertices;
    }


    *ppData = data;
    *pSize  = (size_t)size;
    return PH_SUCCESS;
}

PhStatus ph_mesh_file_build(const char *srcPath, void **ppData, size_t *pSize)
{
    const struct aiScene *scene = aiImportFile(srcPath, 0);
    if (!scene)
    {
        PH_LOG_ERROR("assimp could not import %s: %s", srcPath, aiGetErrorString());
        return PH_ERR_INVALID_ARG;
    }

    unsigned         lightCount = scene->mNumLights;
    struct aiString *lightNames = calloc(lightCount ? lightCount : 1, sizeof(*lightNames));
    if (!lightNames)
    {
        aiReleaseImport(scene);
        return PH_ERR_OUT_OF_MEMORY;
    }
    for (unsigned i = 0; i < scene->mNumLights; i++)
        lightNames[i] = scene->mLights[i]->mName;

    /* On failure this releases the scene. */
    scene = aiApplyPostProcessing(scene, PH_MESH_IMPORT_FLAGS);
    if (!scene)
    {
        PH_LOG_ERROR("assimp could not process %s: %s", srcPath, aiGetErrorString());
        free(lightNames);
        return PH_ERR_INVALID_ARG;
    }
    if (scene->mNumLights != lightCount)
    {
        PH_LOG_ERROR("%s: post-processing changed the light count (%u to %u)", srcPath, lightCount, scene->mNumLights);
        free(lightNames);
        aiReleaseImport(scene);
        return PH_ERR_INVALID_ARG;
    }

    PhStatus status = _mesh_file_build_scene(scene, lightNames, srcPath, ppData, pSize);
    free(lightNames);
    aiReleaseImport(scene);
    return status;
}
