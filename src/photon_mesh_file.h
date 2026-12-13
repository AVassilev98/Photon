#pragma once

#include "photon/photon_mesh.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PH_MESH_FILE_VERSION 5
#define PH_MESH_FILE_NO_STRING UINT32_MAX

typedef struct PhMeshFileHeader {
    char     magic[8];            /* "PHMESH\0\0" */
    uint32_t version;             /* PH_MESH_FILE_VERSION */
    uint32_t headerSize;          /* sizeof(PhMeshFileHeader) */
    uint32_t vertexStride;        /* sizeof(PhVertex) */
    uint32_t textureTypeCount;    /* AI_TEXTURE_TYPE_MAX when baked */
    uint32_t vertexCount;
    uint32_t indexCount;
    uint32_t subMeshCount;
    uint32_t materialCount;
    uint64_t verticesOffset;
    uint64_t indicesOffset;
    uint64_t subMeshesOffset;
    uint64_t materialsOffset;
    uint64_t stringsOffset;
    uint64_t stringsSize;
    uint64_t lightsOffset;
    uint32_t lightCount;
    uint32_t reserved;
} PhMeshFileHeader;

typedef struct PhMeshFileLod {
    uint32_t indexOffset;
    uint32_t indexCount;
    float    error;         /* world units */
    uint32_t reserved;
} PhMeshFileLod;

/* A spatially compact chunk of one material's triangles, with its LODs. */
typedef struct PhMeshFileSubMesh {
    uint32_t      materialIndex;
    uint32_t      lodCount;
    float         boundsMin[3];
    float         boundsMax[3];
    PhMeshFileLod lods[PH_MESH_MAX_LODS];
} PhMeshFileSubMesh;

typedef struct PhMeshFileMaterial {
    uint32_t name;                               /* string offset */
    uint32_t texturePaths[AI_TEXTURE_TYPE_MAX];  /* string offsets, or PH_MESH_FILE_NO_STRING */
    float    baseColorFactor[4];
    float    metallicFactor;
    float    roughnessFactor;
    uint32_t alphaMode;
    float    alphaCutoff;
    uint32_t doubleSided;
} PhMeshFileMaterial;

typedef struct PhMeshFileLight {
    uint32_t name;          /* string offset */
    uint32_t type;          /* PhLightType */
    float    position[3];
    float    direction[3];
    float    color[3];      /* includes intensity */
    uint32_t reserved;
} PhMeshFileLight;

/* A validated view into a mesh file held in memory. */
typedef struct PhMeshFileView {
    const PhMeshFileHeader   *header;
    const PhVertex           *vertices;
    const uint32_t           *indices;
    const PhMeshFileSubMesh  *subMeshes;
    const PhMeshFileMaterial *materials;
    const PhMeshFileLight    *lights;
    const char               *strings;
} PhMeshFileView;

bool ph_mesh_file_validate(const void *data, size_t size, PhMeshFileView *pView, const char **pError);
const char *ph_mesh_file_string(const PhMeshFileView *pView, uint32_t offset);
PhStatus ph_mesh_file_build(const char *srcPath, void **ppData, size_t *pSize);
