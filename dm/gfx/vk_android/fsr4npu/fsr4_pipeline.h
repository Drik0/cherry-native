// Vulkan entry points for FSR 4.1 Lite.
#pragma once

#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>
#include "fsr4_seam_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct WlVkDispatch {
    VkInstance       instance;
    VkPhysicalDevice phys_dev;
    VkDevice         device;
    uint32_t         graphics_qf;

    // Detected optional extension/feature availability
    int has_desc_buf;
    int has_mut_desc;
    int has_ext_ahb;
    int has_bda;
    int has_f16;
    int has_i8;
    int has_int_dot;
    int has_sync2;
    int has_qf_foreign;
    int has_compute_derivs;
    int has_8bit_storage;
    int has_16bit_storage;
    int has_timestamps;
    float timestamp_period;
    uint32_t subgroup_req_stages;
    uint32_t subgroup_min;
    uint32_t subgroup_max;

    // Instance-level dispatch
    PFN_vkGetPhysicalDeviceProperties          GetPhysicalDeviceProperties;
    PFN_vkGetPhysicalDeviceProperties2         GetPhysicalDeviceProperties2;
    PFN_vkGetPhysicalDeviceMemoryProperties    GetPhysicalDeviceMemoryProperties;
    PFN_vkGetPhysicalDeviceFormatProperties    GetPhysicalDeviceFormatProperties;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties GetPhysicalDeviceQueueFamilyProperties;

    // Device-level dispatch
    PFN_vkGetDeviceProcAddr                    GetDeviceProcAddr;
    PFN_vkCreateBuffer                         CreateBuffer;
    PFN_vkDestroyBuffer                        DestroyBuffer;
    PFN_vkGetBufferMemoryRequirements          GetBufferMemoryRequirements;
    PFN_vkBindBufferMemory                     BindBufferMemory;
    PFN_vkGetBufferDeviceAddress               GetBufferDeviceAddress;
    PFN_vkAllocateMemory                       AllocateMemory;
    PFN_vkFreeMemory                           FreeMemory;
    PFN_vkMapMemory                            MapMemory;
    PFN_vkUnmapMemory                          UnmapMemory;
    PFN_vkCreateImage                          CreateImage;
    PFN_vkDestroyImage                         DestroyImage;
    PFN_vkGetImageMemoryRequirements           GetImageMemoryRequirements;
    PFN_vkBindImageMemory                      BindImageMemory;
    PFN_vkCreateImageView                      CreateImageView;
    PFN_vkDestroyImageView                     DestroyImageView;
    PFN_vkCreateSampler                        CreateSampler;
    PFN_vkDestroySampler                       DestroySampler;
    PFN_vkCreateShaderModule                   CreateShaderModule;
    PFN_vkDestroyShaderModule                  DestroyShaderModule;
    PFN_vkCreateDescriptorSetLayout            CreateDescriptorSetLayout;
    PFN_vkDestroyDescriptorSetLayout           DestroyDescriptorSetLayout;
    PFN_vkCreateDescriptorPool                 CreateDescriptorPool;
    PFN_vkDestroyDescriptorPool                DestroyDescriptorPool;
    PFN_vkAllocateDescriptorSets               AllocateDescriptorSets;
    PFN_vkUpdateDescriptorSets                 UpdateDescriptorSets;
    PFN_vkCmdBindDescriptorSets                CmdBindDescriptorSets;
    PFN_vkCreatePipelineLayout                 CreatePipelineLayout;
    PFN_vkDestroyPipelineLayout                DestroyPipelineLayout;
    PFN_vkCreateComputePipelines               CreateComputePipelines;
    PFN_vkDestroyPipeline                      DestroyPipeline;
    PFN_vkCmdBindPipeline                      CmdBindPipeline;
    PFN_vkCmdPushConstants                     CmdPushConstants;
    PFN_vkCmdDispatch                          CmdDispatch;
    PFN_vkCmdPipelineBarrier                   CmdPipelineBarrier;
    PFN_vkCmdPipelineBarrier2                  CmdPipelineBarrier2;
    PFN_vkCmdClearColorImage                   CmdClearColorImage;
    PFN_vkCmdFillBuffer                        CmdFillBuffer;
    PFN_vkCmdCopyBuffer                        CmdCopyBuffer;
    PFN_vkCmdCopyImageToBuffer                 CmdCopyImageToBuffer;
    PFN_vkCmdCopyBufferToImage                 CmdCopyBufferToImage;
    PFN_vkCmdBlitImage                         CmdBlitImage;
    PFN_vkCmdCopyImage                         CmdCopyImage;
    PFN_vkDeviceWaitIdle                       DeviceWaitIdle;

    // Events (for same-frame NPU Sync mode + slot retirement)
    PFN_vkCreateEvent                          CreateEvent;
    PFN_vkDestroyEvent                         DestroyEvent;
    PFN_vkSetEvent                             SetEvent;
    PFN_vkResetEvent                           ResetEvent;
    PFN_vkGetEventStatus                       GetEventStatus;
    PFN_vkCmdSetEvent                          CmdSetEvent;
    PFN_vkCmdResetEvent                        CmdResetEvent;
    PFN_vkCmdWaitEvents                        CmdWaitEvents;

    // Timestamp query pool (for per-frame GPU ms HUD telemetry)
    PFN_vkCreateQueryPool                      CreateQueryPool;
    PFN_vkDestroyQueryPool                     DestroyQueryPool;
    PFN_vkCmdResetQueryPool                    CmdResetQueryPool;
    PFN_vkCmdWriteTimestamp                    CmdWriteTimestamp;
    PFN_vkGetQueryPoolResults                  GetQueryPoolResults;

    // Extension dispatch
    PFN_vkGetDescriptorSetLayoutSizeEXT            GetDescriptorSetLayoutSizeEXT;
    PFN_vkGetDescriptorSetLayoutBindingOffsetEXT   GetDescriptorSetLayoutBindingOffsetEXT;
    PFN_vkGetDescriptorEXT                         GetDescriptorEXT;
    PFN_vkCmdBindDescriptorBuffersEXT              CmdBindDescriptorBuffersEXT;
    PFN_vkCmdSetDescriptorBufferOffsetsEXT         CmdSetDescriptorBufferOffsetsEXT;
    PFN_vkCmdBindDescriptorBufferEmbeddedSamplersEXT CmdBindDescriptorBufferEmbeddedSamplersEXT;
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID GetAndroidHardwareBufferPropertiesANDROID;
} WlVkDispatch;

#ifdef __cplusplus
}
#endif
