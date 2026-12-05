#include <FSRPlugin/FSRPluginPCH.h>

#include <FSRPlugin/FSRNative.h>
#include <RendererFoundation/Device/NativeHooksVulkan.h>

// Only the types are needed: Vulkan functions are fetched through the device's vkGetDeviceProcAddr.
#define VK_NO_PROTOTYPES
#include <vk/ffx_api_vk.h>

static_assert(sizeof(ffxCreateBackendVKDesc) <= sizeof(plFSRBackendDesc::m_Storage));

void plFSRMakeBackendDescVK(plFSRBackendDesc& out_desc, const plGALNativeDevice& device)
{
  ffxCreateBackendVKDesc* pDesc = new (out_desc.m_Storage) ffxCreateBackendVKDesc();
  pDesc->header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
  pDesc->deviceContext.vkDevice = static_cast<VkDevice>(device.m_pDevice);
  pDesc->deviceContext.vkPhysicalDevice = static_cast<VkPhysicalDevice>(device.m_pAdapter);
  pDesc->deviceContext.vkDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(device.m_pfnGetDeviceProcAddr);
  out_desc.m_pHeader = &pDesc->header;
}

FfxApiResource plFSRGetResourceVK(const plGALNativeTexture& texture, uint32_t uiState)
{
  FfxApiResource resource = {};
  resource.resource = texture.m_pResource;
  resource.state = uiState;
  resource.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
  resource.description.format = ffxApiGetSurfaceFormatVK(static_cast<VkFormat>(texture.m_uiNativeFormat));
  resource.description.width = texture.m_uiWidth;
  resource.description.height = texture.m_uiHeight;
  resource.description.depth = 1;
  resource.description.mipCount = texture.m_uiMipLevels;
  resource.description.flags = FFX_API_RESOURCE_FLAGS_NONE;
  resource.description.usage = FFX_API_RESOURCE_USAGE_READ_ONLY;
  if (texture.m_bUnorderedAccess)
    resource.description.usage |= FFX_API_RESOURCE_USAGE_UAV;
  if (texture.m_bDepth)
    resource.description.usage |= FFX_API_RESOURCE_USAGE_DEPTHTARGET;
  return resource;
}

bool plFSRAntiLagInitVK(plFSRAntiLagVK& out_context, const plGALNativeDevice& device)
{
  out_context = {};

  // Late-loaded plugins find what the device was created with here.
  const plGALVulkanDeviceInfo* pInfo = plGALVulkanNativeHooks::GetDeviceInfo();
  if (pInfo == nullptr || !pInfo->IsDeviceExtensionEnabled(VK_AMD_ANTI_LAG_EXTENSION_NAME))
    return false;

  auto pfnGetDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(device.m_pfnGetDeviceProcAddr);
  if (pfnGetDeviceProcAddr == nullptr)
    return false;

  VkDevice vkDevice = static_cast<VkDevice>(device.m_pDevice);
  PFN_vkAntiLagUpdateAMD pfnUpdate = reinterpret_cast<PFN_vkAntiLagUpdateAMD>(pfnGetDeviceProcAddr(vkDevice, "vkAntiLagUpdateAMD"));
  if (pfnUpdate == nullptr)
    return false;

  out_context.m_pDevice = vkDevice;
  out_context.m_pfnUpdate = reinterpret_cast<void*>(pfnUpdate);
  return true;
}

void plFSRAntiLagUpdateVK(const plFSRAntiLagVK& context, bool bEnabled, plUInt32 uiMaxFps, plFSRAntiLagStageVK stage, plUInt64 uiFrameId)
{
  if (context.m_pfnUpdate == nullptr)
    return;

  VkAntiLagPresentationInfoAMD presentation = {VK_STRUCTURE_TYPE_ANTI_LAG_PRESENTATION_INFO_AMD};
  presentation.stage = stage == plFSRAntiLagStageVK::Present ? VK_ANTI_LAG_STAGE_PRESENT_AMD : VK_ANTI_LAG_STAGE_INPUT_AMD;
  presentation.frameIndex = uiFrameId;

  VkAntiLagDataAMD data = {VK_STRUCTURE_TYPE_ANTI_LAG_DATA_AMD};
  data.mode = bEnabled ? VK_ANTI_LAG_MODE_ON_AMD : VK_ANTI_LAG_MODE_OFF_AMD;
  data.maxFPS = uiMaxFps;
  data.pPresentationInfo = stage != plFSRAntiLagStageVK::None ? &presentation : nullptr;

  reinterpret_cast<PFN_vkAntiLagUpdateAMD>(context.m_pfnUpdate)(static_cast<VkDevice>(context.m_pDevice), &data);
}
