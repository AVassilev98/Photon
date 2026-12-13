#include "photon_mesh_file.h"

#include "photon/photon_log.h"
#include <assimp/cimport.h>
#include <assimp/material.h>
#include <assimp/postprocess.h>
#include <assimp/scene.h>
#include <stdlib.h>
#include <string.h>

static const char k_magic[8] = { 'P', 'H', 'M', 'E', 'S', 'H', 0, 0 };

/* Post-processing applied when importing. Part of the baked format: changing
 * it changes the output, so bump PH_MESH_FILE_VERSION with it. */
#define PH_MESH_IMPORT_FLAGS (aiProcess_Triangulate | aiProcess_GenNormals | aiProcess_FlipUVs | \
                              aiProcess_JoinIdenticalVertices | aiProcess_PreTransformVertices)

static uint64_t _align16(uint64_t x)
{
    return (x + 15) & ~(uint64_t)15;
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
        !_section_ok(h->stringsOffset,   h->stringsSize,   1,                          size))
        FAIL("a section runs past the end of the file");

    PhMeshFileView view = {
        .header    = h,
        .vertices  = (const PhVertex *)(bytes + h->verticesOffset),
        .indices   = (const uint32_t *)(bytes + h->indicesOffset),
        .subMeshes = (const PhMeshFileSubMesh *)(bytes + h->subMeshesOffset),
        .materials = (const PhMeshFileMaterial *)(bytes + h->materialsOffset),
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
        for (uint32_t t = 0; t < AI_TEXTURE_TYPE_MAX; t++)
            if (!_string_ok(h, mat->texturePaths[t]))
                FAIL("texture path out of range");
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

PhStatus ph_mesh_file_build(const char *srcPath, void **ppData, size_t *pSize)
{
    const struct aiScene *scene = aiImportFile(srcPath, PH_MESH_IMPORT_FLAGS);
    if (!scene)
    {
        PH_LOG_ERROR("assimp could not import %s: %s", srcPath, aiGetErrorString());
        return PH_ERR_INVALID_ARG;
    }
    if (scene->mNumMeshes == 0)
    {
        PH_LOG_ERROR("%s has no meshes", srcPath);
        aiReleaseImport(scene);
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
        aiReleaseImport(scene);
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
        aiReleaseImport(scene);
        return PH_ERR_OUT_OF_MEMORY;
    }
    bool stringsOk = true;
    for (uint32_t i = 0; i < scene->mNumMaterials && stringsOk; i++)
    {
        const struct aiMaterial *mat = scene->mMaterials[i];
        struct aiString name;
        materials[i].name = aiGetMaterialString(mat, AI_MATKEY_NAME, &name) == aiReturn_SUCCESS
            ? _string_add(&strings, name.data) : PH_MESH_FILE_NO_STRING;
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
    if (!stringsOk)
    {
        free(materials);
        free(strings.data);
        aiReleaseImport(scene);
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
        .stringsSize      = strings.len,
    };
    memcpy(h.magic, k_magic, sizeof(k_magic));
    h.verticesOffset  = _align16(sizeof(h));
    h.indicesOffset   = _align16(h.verticesOffset  + vertexCount * sizeof(PhVertex));
    h.subMeshesOffset = _align16(h.indicesOffset   + indexCount * sizeof(uint32_t));
    h.materialsOffset = _align16(h.subMeshesOffset + (uint64_t)h.subMeshCount * sizeof(PhMeshFileSubMesh));
    h.stringsOffset   = _align16(h.materialsOffset + (uint64_t)h.materialCount * sizeof(PhMeshFileMaterial));
    uint64_t size     = h.stringsOffset + h.stringsSize;

    uint8_t *data = calloc(1, size);
    if (!data)
    {
        free(materials);
        free(strings.data);
        aiReleaseImport(scene);
        return PH_ERR_OUT_OF_MEMORY;
    }

    memcpy(data, &h, sizeof(h));
    memcpy(data + h.materialsOffset, materials, (size_t)h.materialCount * sizeof(PhMeshFileMaterial));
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

        /* Unset normals and UVs stay zero from calloc. */
        for (unsigned v = 0; v < aimesh->mNumVertices; v++)
        {
            PhVertex *dst = &vertices[vertOff + v];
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

    aiReleaseImport(scene);

    *ppData = data;
    *pSize  = (size_t)size;
    return PH_SUCCESS;
}
