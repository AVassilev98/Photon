#pragma once

#include <stdbool.h>
#include "GLFW/glfw3.h"
#include "cglm/types.h"
#include "photon/photon_status.h"
#include "photon_instance.h"
#include "photon_window.h"
#include "foundation/span.h"
#include "vk_mem_alloc.h"

typedef struct PhDevice     *PhDeviceHandle;
typedef VkCommandBuffer      PhCommandBuffer;
typedef VkSubmitInfo         PhQueueSubmitInfo;
typedef VkBufferUsageFlags   PhBufferUsageFlags;
typedef VkSharingMode        PhSharingMode;
typedef VkDescriptorSet      PhDescriptorSet;

typedef struct PhBuffer {
    VkBuffer                  buffer;
    VmaAllocation             allocation;
    VmaAllocationCreateFlags  flags;
    void                     *hostPtr;
    uint32_t                  size;
    VkDeviceAddress           deviceAddress;
} PhBuffer;

typedef struct PhImage {
    VkImage       image;
    VkImageView   defaultView;
    VmaAllocation allocation;
    VkFormat      format;
    VkExtent2D    extent;
    uint32_t      mipLevels;
    VkSemaphore   readySemaphore;
} PhImage;
typedef VkSemaphore     PhSemaphore;
typedef VkSampler       PhSampler;
typedef VkImageView     PhImageView;

typedef struct PhImageCreateInfo {
    uint32_t          width;
    uint32_t          height;
    uint32_t          mipLevels;   /* 0 is treated as 1 */
    VkFormat          format;
    VkImageUsageFlags usage;
    VkImageTiling     tiling;
} PhImageCreateInfo;

typedef struct PhSamplerCreateInfo {
    VkFilter               magFilter;
    VkFilter               minFilter;
    VkSamplerAddressMode   addressModeU;
    VkSamplerAddressMode   addressModeV;
    VkSamplerAddressMode   addressModeW;
    VkBool32               anisotropyEnable;
    float                  maxAnisotropy;
    VkBool32               compareEnable;
    VkCompareOp            compareOp;
    VkBorderColor          borderColor;
} PhSamplerCreateInfo;

typedef enum PhQueueType {
    PH_QUEUE_TYPE_GRAPHICS_BIT = 0x1,
    PH_QUEUE_TYPE_COMPUTE_BIT = 0x2,
    PH_QUEUE_TYPE_TRANSFER_BIT = 0x4,
} PhQueueType;
#define PH_NUM_QUEUE_TYPES 3UL

typedef struct PhCapability {
    uint32_t discrete               : 1;
    uint32_t rtCapable              : 1;
    uint32_t swapchain              : 1;
    uint32_t graphicsQueue          : 1;
    uint32_t asyncComputeQueue      : 1;
    uint32_t dedicatedTransfer      : 1;
    uint32_t samplerAnisotropy      : 1;
    uint32_t fillModeNonSolid       : 1;
    uint32_t wideLines              : 1;
    uint32_t largePoints            : 1;
    uint32_t multiDrawIndirect      : 1;
    uint32_t shaderInt64            : 1;
    uint32_t shaderFloat64          : 1;
    uint32_t bufferDeviceAddress    : 1;
    uint32_t descriptorIndexing     : 1;
    uint32_t timelineSemaphore      : 1;
    uint32_t dynamicRendering       : 1;
    uint32_t extendedDynamicState   : 1;
    uint32_t synchronization2       : 1;
    uint32_t textureCompressionBC   : 1;
    PhExtent2D minimumImageDimensions;
    uint32_t   minPushConstantsSize;
    uint64_t   minimumVRAM;
} PhCapability;

typedef VkSurfaceFormatKHR PhSurfaceFormat;
typedef VkPresentModeKHR PhPresentMode;

typedef struct PhPresentOptions {
    PhSurfaceFormat format;
    PhPresentMode mode;
} PhPresentOptions;

typedef struct PhDeviceInfo {
    char *pName;
    PhDeviceHandle handle;
    PhCapability capabilities;
} PhDeviceInfo;
FDN_SPAN_DEFINE(PhDeviceInfo, PhDeviceInfoSpan)

typedef struct PhDescriptorWrite {
    PhDescriptorSet              set;
    uint32_t                     binding;
    uint32_t                     arrayElement;
    VkDescriptorType             type;
    uint32_t                     count;
    const VkDescriptorBufferInfo *pBufferInfo;
    const VkDescriptorImageInfo  *pImageInfo;
} PhDescriptorWrite;

typedef PhStatus (*PhPerFrameCreateFn)(PhDeviceHandle, void *userdata, uint32_t frameIndex, void *out);
typedef PhStatus (*PhPerFrameRecreateFn)(PhDeviceHandle, void *userdata, void *resource, PhExtent2D newExtent);
typedef void     (*PhPerFrameDestroyFn)(PhDeviceHandle, void *resource);

typedef struct PhPerFrameResourceCreateInfo {
    PhPerFrameCreateFn createFn;
    PhPerFrameDestroyFn destroyFn;
    // optional
    PhPerFrameRecreateFn recreateFn;
    void *recreateData;
} PhPerFrameResourceCreateInfo;
typedef uint32_t PhPerFrameResourceHandle;

typedef struct PhTextureCreateInfo {
    VkFormat format;
    void *data;
    uint32_t width;
    uint32_t height;
    uint32_t elemSize;

    /* Optional, for pre-built mip chains (e.g. KTX2). When levelCount is 0
     * the data is a single uncompressed level of width * height * elemSize
     * bytes. Otherwise data holds dataSize bytes, and level i starts at
     * pLevelOffsets[i], level 0 being the largest. */
    uint32_t        levelCount;
    const uint64_t *pLevelOffsets;
    size_t          dataSize;
} PhTextureCreateInfo;

typedef struct PhTexture {
    PhImage image;
    PhImageView imageView;
    PhSampler imageSampler;
} PhTexture;

struct PhPipeline;

PhStatus ph_devices_enumerate(PhInstanceHandle hInstance, PhCapability caps, PhDeviceInfoSpan *ppDeviceInfo);

PhStatus ph_device_surface_format_supported(PhDeviceHandle hDevice, PhWindowHandle hWindow, VkSurfaceFormatKHR format, bool *pSupported);
PhStatus ph_device_window_attach(PhDeviceHandle hDevice, PhWindowHandle hWindow, PhPresentOptions opts);
PhStatus ph_device_swapchain_recreate(PhDeviceHandle hDevice);
PhStatus ph_device_extent_get(PhDeviceHandle hDevice, PhExtent2D *pExtent);
PhStatus ph_device_frame_index_get(PhDeviceHandle hDevice, size_t *pIndex);
PhStatus ph_device_create_staging_buffer(PhDeviceHandle hDevice, uint32_t size);
PhStatus ph_device_command_buffer_create(PhDeviceHandle hDevice, PhQueueType type, size_t count, PhCommandBuffer *pBuffers);
PhStatus ph_device_command_buffer_destroy(PhDeviceHandle hDevice, PhQueueType type, size_t count, PhCommandBuffer *pBuffers);
PhStatus ph_device_semaphore_create(PhDeviceHandle hDevice, PhSemaphore *out);
PhStatus ph_device_semaphore_destroy(PhDeviceHandle hDevice, PhSemaphore sem);
PhStatus ph_device_queue_submit(PhDeviceHandle handle, PhQueueType type, PhQueueSubmitInfo *submitInfo);
PhStatus ph_device_wait_idle(PhDeviceHandle hDevice);
PhStatus ph_device_present_image_get_next(PhDeviceHandle hDevice, PhImage *image);
PhStatus ph_device_present(PhDeviceHandle hDevice, PhSemaphore *pWaitSemaphores, size_t numSemaphores);
PhStatus ph_device_buffer_create(PhDeviceHandle hDevice, PhQueueType queueTypeFlags, uint32_t size, PhBufferUsageFlags flags, PhSharingMode sharing, PhBuffer *out, VmaAllocationCreateFlags vmaFlags);
PhStatus ph_device_buffer_destroy(PhDeviceHandle hDevice, PhBuffer *buffer);
PhStatus ph_device_buffer_upload(PhDeviceHandle hDevice, void *cpuData, uint32_t size, PhBuffer dest);
PhStatus ph_device_buffer_map(PhDeviceHandle hDevice, PhBuffer *buffer);
PhStatus ph_device_descriptor_sets_allocate(PhDeviceHandle hDevice, const VkDescriptorSetLayout *pLayouts, uint32_t count, PhDescriptorSet *pOut);
PhStatus ph_device_descriptor_sets_free(PhDeviceHandle hDevice, PhDescriptorSet *pSets, uint32_t count);
PhStatus ph_device_descriptor_sets_write(PhDeviceHandle hDevice, const PhDescriptorWrite *pWrites, uint32_t writeCount);
PhStatus ph_device_camera_view_get(PhDeviceHandle hDevice, mat4 view);
PhStatus ph_device_camera_sensitivity_set(PhDeviceHandle hDevice, float moveSensitivity, float rotateSensitivity);
PhStatus ph_device_per_frame_register(PhDeviceHandle hDevice, size_t elemSize, PhPerFrameCreateFn create, PhPerFrameDestroyFn destroy, PhPerFrameRecreateFn recreate, PhPerFrameResourceHandle *pHandle);
PhStatus ph_device_per_frame_create(PhDeviceHandle hDevice, PhPerFrameResourceHandle handle, void *pCreateParams);
PhStatus ph_device_per_frame_destroy(PhDeviceHandle hDevice, PhPerFrameResourceHandle handle);
PhStatus ph_device_per_frame_get(PhDeviceHandle hDevice, PhPerFrameResourceHandle handle, void **ppOut);
PhStatus ph_device_per_frame_get_at(PhDeviceHandle hDevice, PhPerFrameResourceHandle handle, uint32_t index, void **ppOut);
PhStatus ph_device_per_frame_unregister(PhDeviceHandle hDevice, PhPerFrameResourceHandle handle);
PhStatus ph_device_image_create(PhDeviceHandle hDevice, const PhImageCreateInfo *pInfo, PhImage *pOut);
PhStatus ph_device_image_upload(PhDeviceHandle hDevice, const void *cpuData, uint32_t size, PhImage *pImage);
PhStatus ph_device_image_upload_levels(PhDeviceHandle hDevice, const void *cpuData, uint32_t size, const uint64_t *pLevelOffsets, uint32_t levelCount, PhImage *pImage);
bool     ph_device_supports_bc(PhDeviceHandle hDevice);
PhStatus ph_device_image_destroy(PhDeviceHandle hDevice, PhImage *pImage);
PhStatus ph_device_image_view_create(PhDeviceHandle hDevice, VkImage image, VkFormat format, VkImageAspectFlags aspectMask, PhImageView *pOut);
PhStatus ph_device_image_view_destroy(PhDeviceHandle hDevice, PhImageView view);
PhStatus ph_device_sampler_create(PhDeviceHandle hDevice, const PhSamplerCreateInfo *pInfo, PhSampler *pOut);
PhStatus ph_device_sampler_destroy(PhDeviceHandle hDevice, PhSampler sampler);
PhStatus ph_device_texture_create(PhDeviceHandle hDevice, PhTextureCreateInfo *pCreateInfo, PhTexture *pOut);
PhStatus ph_device_texture_destroy(PhDeviceHandle hDevice, PhTexture *pOut);