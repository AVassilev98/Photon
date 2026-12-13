#include "photon_mesh_file.h"

#include "photon/photon_log.h"
#include <assimp/GltfMaterial.h>
#include <assimp/cimport.h>
#include <assimp/material.h>
#include <assimp/postprocess.h>
#include <assimp/scene.h>
#include <meshoptimizer.h>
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
        if (sub->lodCount == 0 || sub->lodCount > PH_MESH_MAX_LODS)
            FAIL("submesh LOD count out of range");
        for (uint32_t l = 0; l < sub->lodCount; l++)
            if (sub->lods[l].indexOffset > h->indexCount ||
                sub->lods[l].indexCount > h->indexCount - sub->lods[l].indexOffset ||
                sub->lods[l].indexCount % 3 != 0 || !isfinite(sub->lods[l].error))
                FAIL("submesh LOD index range out of bounds");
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

/* ---- Geometry: spatial chunks with LODs ---------------------------------- */

/* Triangles per chunk: small enough to cull usefully, large enough that the draw count stays low. */
#define PH_MESH_CHUNK_TRIANGLES 8192
/* Simplification error budget, relative to the source mesh's extent. Generous: the renderer
 * picks a LOD by its recorded error, so a coarse LOD is only used where it can't be seen. */
#define PH_MESH_LOD_MAX_ERROR 0.1f

typedef struct Geometry {
    PhVertex          *vertices;
    uint32_t           vertexCount;
    uint32_t          *indices;
    size_t             indexCount;
    size_t             indexCap;
    PhMeshFileSubMesh *chunks;
    size_t             chunkCount;
    size_t             chunkCap;
} Geometry;

static void _geometry_free(Geometry *g)
{
    free(g->vertices);
    free(g->indices);
    free(g->chunks);
}

static bool _grow(void **data, size_t *cap, size_t need, size_t elemSize)
{
    if (need <= *cap)
        return true;
    size_t c = *cap ? *cap : 1024;
    while (c < need)
        c *= 2;
    void *p = realloc(*data, c * elemSize);
    if (!p)
        return false;
    *data = p;
    *cap  = c;
    return true;
}

static bool _chunk_append_lod(Geometry *g, PhMeshFileSubMesh *chunk, const uint32_t *local, size_t count,
                              uint32_t base, float error)
{
    if (!_grow((void **)&g->indices, &g->indexCap, g->indexCount + count, sizeof(uint32_t)))
        return false;
    chunk->lods[chunk->lodCount++] = (PhMeshFileLod){
        .indexOffset = (uint32_t)g->indexCount,
        .indexCount  = (uint32_t)count,
        .error       = error,
    };
    for (size_t i = 0; i < count; i++)
        g->indices[g->indexCount++] = base + local[i];
    return true;
}

/* tri holds count indices local to the source mesh, whose vertices start at base. Chunk
 * borders are locked while simplifying so neighbouring chunks at different LODs still meet. */
static bool _chunk_add(Geometry *g, const uint32_t *tri, size_t count, uint32_t base, uint32_t vertexCount,
                       uint32_t material, float scale, uint32_t *scratch)
{
    if (!_grow((void **)&g->chunks, &g->chunkCap, g->chunkCount + 1, sizeof(*g->chunks)))
        return false;
    PhMeshFileSubMesh *chunk = &g->chunks[g->chunkCount++];
    memset(chunk, 0, sizeof(*chunk));
    chunk->materialIndex = material;

    const PhVertex *verts = g->vertices + base;
    for (int c = 0; c < 3; c++)
    {
        chunk->boundsMin[c] = FLT_MAX;
        chunk->boundsMax[c] = -FLT_MAX;
    }
    for (size_t i = 0; i < count; i++)
        for (int c = 0; c < 3; c++)
        {
            chunk->boundsMin[c] = fminf(chunk->boundsMin[c], verts[tri[i]].position[c]);
            chunk->boundsMax[c] = fmaxf(chunk->boundsMax[c], verts[tri[i]].position[c]);
        }

    meshopt_optimizeVertexCache(scratch, tri, count, vertexCount);
    if (!_chunk_append_lod(g, chunk, scratch, count, base, 0.0f))
        return false;

    float  error     = 0.0f;
    size_t prevCount = count;
    while (chunk->lodCount < PH_MESH_MAX_LODS)
    {
        size_t target = prevCount / 6 * 3;
        if (target < 3)
            break;
        float  lodError = 0.0f;
        size_t n        = meshopt_simplify(scratch, tri, count, verts[0].position, vertexCount, sizeof(PhVertex),
                                           target, PH_MESH_LOD_MAX_ERROR, meshopt_SimplifyLockBorder, &lodError);
        /* Stop once simplification stalls: the border or the error budget allows no more. */
        if (n == 0 || n > prevCount * 3 / 4)
            break;
        meshopt_optimizeVertexCache(scratch, scratch, n, vertexCount);
        error = fmaxf(error, lodError * scale);
        if (!_chunk_append_lod(g, chunk, scratch, n, base, error))
            return false;
        prevCount = n;
    }
    return true;
}

static PhStatus _geometry_build(const struct aiScene *scene, const char *srcPath, Geometry *g)
{
    uint64_t vertexCount = 0;
    uint64_t triCount    = 0;
    for (unsigned m = 0; m < scene->mNumMeshes; m++)
    {
        vertexCount += scene->mMeshes[m]->mNumVertices;
        for (unsigned f = 0; f < scene->mMeshes[m]->mNumFaces; f++)
            triCount += scene->mMeshes[m]->mFaces[f].mNumIndices == 3;
    }
    if (vertexCount == 0 || triCount == 0 || vertexCount > UINT32_MAX || triCount * 3 > UINT32_MAX)
    {
        PH_LOG_ERROR("%s: unsupported mesh size (%llu vertices, %llu triangles)", srcPath,
                     (unsigned long long)vertexCount, (unsigned long long)triCount);
        return PH_ERR_INVALID_ARG;
    }
    PH_LOG_INFO("Imported %s: %u meshes, %llu vertices, %llu triangles, %u materials", srcPath,
                scene->mNumMeshes, (unsigned long long)vertexCount, (unsigned long long)triCount,
                scene->mNumMaterials);

    g->vertexCount = (uint32_t)vertexCount;
    g->vertices    = calloc(vertexCount, sizeof(PhVertex));
    uint32_t *scratch = malloc(PH_MESH_CHUNK_TRIANGLES * 3 * sizeof(uint32_t));
    if (!g->vertices || !scratch || !_grow((void **)&g->indices, &g->indexCap, triCount * 3 * 2, sizeof(uint32_t)))
    {
        free(scratch);
        return PH_ERR_OUT_OF_MEMORY;
    }

    uint32_t vertOff = 0;
    for (unsigned m = 0; m < scene->mNumMeshes; m++)
    {
        const struct aiMesh *aimesh = scene->mMeshes[m];

        /* Unset normals and UVs stay zero from calloc. */
        for (unsigned v = 0; v < aimesh->mNumVertices; v++)
        {
            PhVertex *dst = &g->vertices[vertOff + v];
            dst->position[0] = aimesh->mVertices[v].x;
            dst->position[1] = aimesh->mVertices[v].y;
            dst->position[2] = aimesh->mVertices[v].z;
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

        /* Triangles only: Triangulate leaves points and lines as they are. */
        size_t meshIndexCount = 0;
        for (unsigned f = 0; f < aimesh->mNumFaces; f++)
            meshIndexCount += aimesh->mFaces[f].mNumIndices == 3 ? 3 : 0;
        if (meshIndexCount == 0)
        {
            vertOff += aimesh->mNumVertices;
            continue;
        }

        uint32_t *local  = malloc(meshIndexCount * sizeof(uint32_t));
        uint32_t *sorted = malloc(meshIndexCount * sizeof(uint32_t));
        if (!local || !sorted)
        {
            free(local);
            free(sorted);
            free(scratch);
            return PH_ERR_OUT_OF_MEMORY;
        }
        size_t n = 0;
        for (unsigned f = 0; f < aimesh->mNumFaces; f++)
            if (aimesh->mFaces[f].mNumIndices == 3)
                for (unsigned i = 0; i < 3; i++)
                    local[n++] = aimesh->mFaces[f].mIndices[i];

        /* Spatial order makes each consecutive run of triangles a compact chunk. */
        const float *positions = g->vertices[vertOff].position;
        meshopt_spatialSortTriangles(sorted, local, meshIndexCount, positions, aimesh->mNumVertices, sizeof(PhVertex));
        float scale = meshopt_simplifyScale(positions, aimesh->mNumVertices, sizeof(PhVertex));

        bool ok = true;
        for (size_t start = 0; start < meshIndexCount && ok; start += PH_MESH_CHUNK_TRIANGLES * 3)
        {
            size_t count = meshIndexCount - start;
            if (count > PH_MESH_CHUNK_TRIANGLES * 3)
                count = PH_MESH_CHUNK_TRIANGLES * 3;
            ok = _chunk_add(g, sorted + start, count, vertOff, aimesh->mNumVertices, aimesh->mMaterialIndex, scale,
                            scratch);
        }
        free(local);
        free(sorted);
        if (!ok)
        {
            free(scratch);
            return PH_ERR_OUT_OF_MEMORY;
        }
        vertOff += aimesh->mNumVertices;
    }
    free(scratch);

    if (g->indexCount > UINT32_MAX || g->chunkCount > UINT32_MAX)
    {
        PH_LOG_ERROR("%s: too many indices with LODs (%zu)", srcPath, g->indexCount);
        return PH_ERR_INVALID_ARG;
    }

    size_t lodIndices = g->indexCount - triCount * 3;
    PH_LOG_INFO("Baked %s: %zu chunks, LODs add %zu indices (%.0f%%)", srcPath, g->chunkCount, lodIndices,
                100.0 * (double)lodIndices / (double)(triCount * 3));
    return PH_SUCCESS;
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

    Geometry geo    = { 0 };
    PhStatus status = _geometry_build(scene, srcPath, &geo);
    if (status != PH_SUCCESS)
    {
        _geometry_free(&geo);
        return status;
    }

    /* Strings first: their total size decides the file size. */
    StringBlock strings = { 0 };
    PhMeshFileMaterial *materials = calloc(scene->mNumMaterials ? scene->mNumMaterials : 1, sizeof(*materials));
    if (!materials)
    {
        _geometry_free(&geo);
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
        _geometry_free(&geo);
        return PH_ERR_OUT_OF_MEMORY;
    }

    PhMeshFileHeader h = {
        .version          = PH_MESH_FILE_VERSION,
        .headerSize       = sizeof(PhMeshFileHeader),
        .vertexStride     = sizeof(PhVertex),
        .textureTypeCount = AI_TEXTURE_TYPE_MAX,
        .vertexCount      = geo.vertexCount,
        .indexCount       = (uint32_t)geo.indexCount,
        .subMeshCount     = (uint32_t)geo.chunkCount,
        .materialCount    = scene->mNumMaterials,
        .lightCount       = lightCount,
        .stringsSize      = strings.len,
    };
    memcpy(h.magic, k_magic, sizeof(k_magic));
    h.verticesOffset  = _align16(sizeof(h));
    h.indicesOffset   = _align16(h.verticesOffset  + (uint64_t)h.vertexCount * sizeof(PhVertex));
    h.subMeshesOffset = _align16(h.indicesOffset   + (uint64_t)h.indexCount * sizeof(uint32_t));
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
        _geometry_free(&geo);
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

    memcpy(data + h.verticesOffset, geo.vertices, (size_t)h.vertexCount * sizeof(PhVertex));
    memcpy(data + h.indicesOffset, geo.indices, (size_t)h.indexCount * sizeof(uint32_t));
    memcpy(data + h.subMeshesOffset, geo.chunks, (size_t)h.subMeshCount * sizeof(PhMeshFileSubMesh));
    _geometry_free(&geo);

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
