#pragma once
#include "cglm/cglm.h"
#include "foundation/span.h"
#include "foundation/vec.h"
#include "photon/photon_device.h"
#include "photon/photon_pipeline.h"
#include "photon/photon_status.h"
#include "assimp/material.h"


typedef struct PhVertex {
    vec3 position;
    vec3 normal;
    vec2 texCoord;
    vec4 tangent;
} PhVertex;
FDN_SPAN_DEFINE(PhVertex, PhVertexSpan)
FDN_SPAN_DEFINE(uint32_t, PhIndexSpan)


#define PH_MATERIAL_NO_TEXTURE UINT32_MAX

typedef enum PhAlphaMode {
    PH_ALPHA_MODE_OPAQUE = 0,
    PH_ALPHA_MODE_MASK   = 1,
    PH_ALPHA_MODE_BLEND  = 2,
} PhAlphaMode;

FDN_VEC_DEFINE(PhTexture, MatTexVec)
typedef struct PhMaterial {
    char *name;
    uint32_t textureHandles[AI_TEXTURE_TYPE_MAX];
    vec4 baseColorFactor;
    float metallicFactor;
    float roughnessFactor;
    PhAlphaMode alphaMode;
    float alphaCutoff;
    bool doubleSided;
    MatTexVec textures;
    PhPerFrameResourceHandle descriptorHandle;
} PhMaterial;
FDN_VEC_DEFINE(PhMaterial, MaterialVec)

#define PH_MESH_MAX_LODS 4

typedef struct PhSubMeshLod {
    uint32_t indexOffset;
    uint32_t indexCount;
    float error;            /* world units the geometry deviates from LOD 0 */
} PhSubMeshLod;

typedef struct PhSubMesh {
    size_t numIndices;      /* LOD 0 */
    uint32_t indicesHandle; /* LOD 0 */
    uint32_t materialHandle;
    uint32_t lodCount;
    PhSubMeshLod lods[PH_MESH_MAX_LODS];
    vec3 boundsMin;
    vec3 boundsMax;
} PhSubMesh;

FDN_VEC_DEFINE(PhSubMesh, PhSubMeshVec)

typedef enum PhLightType {
    PH_LIGHT_TYPE_DIRECTIONAL = 0,
    PH_LIGHT_TYPE_POINT       = 1,
    PH_LIGHT_TYPE_SPOT        = 2,
} PhLightType;

typedef struct PhLight {
    char *name;
    PhLightType type;
    vec3 position;
    vec3 direction;
    vec3 color;
} PhLight;
FDN_VEC_DEFINE(PhLight, PhLightVec)


typedef struct PhMesh {
    PhVertexSpan vertices;
    PhIndexSpan indices;
    PhBuffer gpuVertexBuffer;
    PhBuffer gpuIndexBuffer;
    PhSubMeshVec subMeshes;
    MaterialVec materials;
    PhLightVec lights;
    vec3 boundsMin;
    vec3 boundsMax;
} PhMesh;


typedef struct PhRenderObject {
    PhPipeline *pipeline;
    PhMesh       *mesh;
} PhRenderObject;

typedef struct PhRenderObjectCreateInfo {
    PhPipeline *pipeline;
    PhMesh     *mesh;
} PhRenderObjectCreateInfo;
PhStatus ph_render_object_create(PhRenderObjectCreateInfo createInfo, PhRenderObject *out);
PhStatus ph_mesh_create(PhDeviceHandle hDevice, PhVertexSpan vertices, PhIndexSpan indices, PhMesh *out);
PhStatus ph_mesh_create_from_file(PhDeviceHandle hDevice, const char *path, PhMesh *out);
PhStatus ph_mesh_bake(const char *srcPath, const char *outPath);