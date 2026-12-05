#include <FSRPlugin/FSRPluginPCH.h>

#include <FSRPlugin/FSRFrameGenerationVK.h>
#include <FSRPlugin/FSRNative.h>
#include <FSRPlugin/FSRRuntime.h>
#include <Foundation/Threading/Mutex.h>
#include <RendererFoundation/CommandEncoder/CommandEncoder.h>
#include <RendererFoundation/Device/Device.h>
#include <RendererFoundation/Device/NativeHooks.h>
#include <RendererFoundation/Device/NativeHooksVulkan.h>

// Only the types are needed: Vulkan functions are fetched through the device's vkGetDeviceProcAddr.
#define VK_NO_PROTOTYPES
#include <ffx_framegeneration.h>
#include <vk/ffx_api_framegeneration_vk.h>
#include <vk/ffx_api_vk.h>

namespace
{
  /// Queues the frame generation swap chain uses besides the engine's graphics queue.
  constexpr plUInt32 s_uiExtraGraphicsQueues = 1;
  constexpr plUInt32 s_uiExtraComputeQueues = 3;

  /// The FidelityFX destroy function takes an extra context argument the engine's function table has no room for. The
  /// argument is unused by the current FidelityFX swap chain.
  PFN_vkDestroySwapchainFFXAPI s_pfnDestroySwapchainFFX = nullptr;

  void VKAPI_CALL DestroySwapchainFFX(VkDevice device, VkSwapchainKHR swapchain, const VkAllocationCallbacks* pAllocator)
  {
    if (s_pfnDestroySwapchainFFX != nullptr)
      s_pfnDestroySwapchainFFX(device, swapchain, pAllocator, nullptr);
  }

  class plFSRFrameGenerationVKImpl;

  class plFSRFrameGenerationHookVK : public plGALVulkanNativeHook
  {
  public:
    explicit plFSRFrameGenerationHookVK(plFSRFrameGenerationVKImpl& ref_impl)
      : m_Impl(ref_impl)
    {
    }

    virtual plStringView GetName() const override { return "FSR Frame Generation"; }
    virtual void GetDeviceRequirements(const plGALVulkanPhysicalDeviceInfo& info, plGALVulkanDeviceRequirements& inout_requirements) override;
    virtual bool CreateSwapChain(const plGALVulkanSwapChainCreateInfo& info, plGALVulkanSwapChainFunctions& inout_functions, void*& out_pSwapChain) override;
    virtual void OnSwapChainDestroying(plGALSwapChain* pSwapChain, void* pNativeSwapChain) override;

  private:
    plFSRFrameGenerationVKImpl& m_Impl;
  };

  class plFSRFrameGenerationVKImpl : public plFSRFrameGenerationVK
  {
  public:
    explicit plFSRFrameGenerationVKImpl(const plFrameGenerationBackend* pOwner)
      : m_pOwner(pOwner)
      , m_Hook(*this)
    {
    }

    ~plFSRFrameGenerationVKImpl()
    {
      PL_LOCK(m_Mutex);
      DestroyContexts();
    }

    virtual bool IsSupported(plGALDevice& ref_device) override;
    virtual void Configure(bool bEnabled) override;
    virtual void ExecuteSceneInputs(plGALCommandEncoder& ref_encoder, const plFrameGenerationSceneParams& params) override;
    virtual void ExecuteHudless(plGALCommandEncoder& ref_encoder, const plFrameGenerationHudlessParams& params) override;
    virtual void AddStats(plFrameGenerationStats& ref_stats) const override;
    virtual void Shutdown() override;

    bool CreateSwapChain(const plGALVulkanSwapChainCreateInfo& info, plGALVulkanSwapChainFunctions& inout_functions, void*& out_pSwapChain);
    void OnSwapChainDestroying(void* pNativeSwapChain);

  private:
    static constexpr plUInt32 s_uiHudlessCopies = 3;
    static constexpr plUInt64 s_uiRetireFrames = 4;

    struct Context
    {
      plFSRFrameGenerationVKImpl* m_pImpl = nullptr;
      ffxContext m_Context = nullptr;
      plUInt64 m_uiPreparedFrameId = plMath::MaxValue<plUInt64>();
    };

    struct Image
    {
      VkImage m_Image = VK_NULL_HANDLE;
      VkDeviceMemory m_Memory = VK_NULL_HANDLE;
      bool m_bInitialized = false; ///< Still in VK_IMAGE_LAYOUT_UNDEFINED until the first copy.
    };

    struct RetiredImage
    {
      Image m_Image;
      plUInt64 m_uiFrameId = 0;
    };

    struct RetiredContext
    {
      Context* m_pContext = nullptr;
      plUInt64 m_uiFrameId = 0;
    };

    struct Functions
    {
      PFN_vkGetDeviceQueue m_GetDeviceQueue = nullptr;
      PFN_vkGetPhysicalDeviceSurfaceSupportKHR m_GetSurfaceSupport = nullptr;
      PFN_vkGetPhysicalDeviceMemoryProperties m_GetMemoryProperties = nullptr;
      PFN_vkCreateImage m_CreateImage = nullptr;
      PFN_vkDestroyImage m_DestroyImage = nullptr;
      PFN_vkGetImageMemoryRequirements m_GetImageMemoryRequirements = nullptr;
      PFN_vkAllocateMemory m_AllocateMemory = nullptr;
      PFN_vkFreeMemory m_FreeMemory = nullptr;
      PFN_vkBindImageMemory m_BindImageMemory = nullptr;
      PFN_vkCmdPipelineBarrier m_CmdPipelineBarrier = nullptr;
      PFN_vkCmdCopyImage m_CmdCopyImage = nullptr;
    };

    static ffxReturnCode_t DispatchFrameGeneration(ffxDispatchDescFrameGeneration* pParams, void* pUserContext);

    bool LoadRuntime();
    bool LoadFunctions(const plGALVulkanDeviceInfo& info);
    bool EnsureFrameGenerationContext(plUInt32 uiWidth, plUInt32 uiHeight, VkFormat hudlessFormat, plUInt64 uiFrameId);
    bool CreateImage(plUInt32 uiWidth, plUInt32 uiHeight, VkFormat format, Image& out_image);
    void DestroyImage(Image& ref_image);
    void RetireFrameGenerationContext(plUInt64 uiFrameId);
    void DestroyContext(Context* pContext);
    void DestroyContexts();
    void ReleaseRetired(plUInt64 uiFrameId, bool bAll);
    void WaitForPresents();
    void ConfigureDisabled();

    friend class plFSRFrameGenerationHookVK;

    const plFrameGenerationBackend* m_pOwner = nullptr;
    plFSRFrameGenerationHookVK m_Hook;

    mutable plMutex m_Mutex;
    plFSRRuntime m_Runtime;
    Functions m_Functions;
    const plGALVulkanDeviceInfo* m_pDeviceInfo = nullptr;

    ffxContext m_SwapChainContext = nullptr;
    VkSwapchainKHR m_SwapChain = VK_NULL_HANDLE;
    VkFormat m_BackBufferFormat = VK_FORMAT_UNDEFINED;

    Context* m_pFrameGenerationContext = nullptr;
    plUInt32 m_uiContextWidth = 0;
    plUInt32 m_uiContextHeight = 0;
    VkFormat m_ContextHudlessFormat = VK_FORMAT_UNDEFINED;
    bool m_bContextDepthInverted = false;
    Image m_HudlessCopies[s_uiHudlessCopies];
    plDynamicArray<RetiredImage> m_RetiredImages;
    plDynamicArray<RetiredContext> m_RetiredContexts;

    bool m_bEnabled = false;
    bool m_bDepthInverted = false;
    plUInt64 m_uiLastFrameId = 0;
  };

  void plFSRFrameGenerationHookVK::GetDeviceRequirements(const plGALVulkanPhysicalDeviceInfo& info, plGALVulkanDeviceRequirements& inout_requirements)
  {
    PL_IGNORE_UNUSED(info);
    inout_requirements.m_uiExtraGraphicsQueues = s_uiExtraGraphicsQueues;
    inout_requirements.m_uiExtraComputeQueues = s_uiExtraComputeQueues;
  }

  bool plFSRFrameGenerationHookVK::CreateSwapChain(const plGALVulkanSwapChainCreateInfo& info, plGALVulkanSwapChainFunctions& inout_functions, void*& out_pSwapChain)
  {
    return m_Impl.CreateSwapChain(info, inout_functions, out_pSwapChain);
  }

  void plFSRFrameGenerationHookVK::OnSwapChainDestroying(plGALSwapChain* pSwapChain, void* pNativeSwapChain)
  {
    PL_IGNORE_UNUSED(pSwapChain);
    m_Impl.OnSwapChainDestroying(pNativeSwapChain);
  }

  bool plFSRFrameGenerationVKImpl::LoadRuntime()
  {
    static const char* const s_Effects[] = {"amd_fidelityfx_framegeneration_vk.dll"};
    return m_Runtime.Load(plGALNativeApi::Vulkan, s_Effects);
  }

  bool plFSRFrameGenerationVKImpl::LoadFunctions(const plGALVulkanDeviceInfo& info)
  {
    if (m_pDeviceInfo == &info && m_Functions.m_CmdCopyImage != nullptr)
      return true;

    m_Functions = {};
    m_pDeviceInfo = &info;

    auto pfnGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(info.m_pfnGetInstanceProcAddr);
    auto pfnGetDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(info.m_pfnGetDeviceProcAddr);
    if (pfnGetInstanceProcAddr == nullptr || pfnGetDeviceProcAddr == nullptr)
      return false;

    VkInstance instance = static_cast<VkInstance>(info.m_pInstance);
    VkDevice device = static_cast<VkDevice>(info.m_pDevice);

    m_Functions.m_GetSurfaceSupport = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceSupportKHR>(pfnGetInstanceProcAddr(instance, "vkGetPhysicalDeviceSurfaceSupportKHR"));
    m_Functions.m_GetMemoryProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(pfnGetInstanceProcAddr(instance, "vkGetPhysicalDeviceMemoryProperties"));
    m_Functions.m_GetDeviceQueue = reinterpret_cast<PFN_vkGetDeviceQueue>(pfnGetDeviceProcAddr(device, "vkGetDeviceQueue"));
    m_Functions.m_CreateImage = reinterpret_cast<PFN_vkCreateImage>(pfnGetDeviceProcAddr(device, "vkCreateImage"));
    m_Functions.m_DestroyImage = reinterpret_cast<PFN_vkDestroyImage>(pfnGetDeviceProcAddr(device, "vkDestroyImage"));
    m_Functions.m_GetImageMemoryRequirements = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(pfnGetDeviceProcAddr(device, "vkGetImageMemoryRequirements"));
    m_Functions.m_AllocateMemory = reinterpret_cast<PFN_vkAllocateMemory>(pfnGetDeviceProcAddr(device, "vkAllocateMemory"));
    m_Functions.m_FreeMemory = reinterpret_cast<PFN_vkFreeMemory>(pfnGetDeviceProcAddr(device, "vkFreeMemory"));
    m_Functions.m_BindImageMemory = reinterpret_cast<PFN_vkBindImageMemory>(pfnGetDeviceProcAddr(device, "vkBindImageMemory"));
    m_Functions.m_CmdPipelineBarrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(pfnGetDeviceProcAddr(device, "vkCmdPipelineBarrier"));
    m_Functions.m_CmdCopyImage = reinterpret_cast<PFN_vkCmdCopyImage>(pfnGetDeviceProcAddr(device, "vkCmdCopyImage"));

    const Functions& f = m_Functions;
    const bool bComplete = f.m_GetDeviceQueue && f.m_GetSurfaceSupport && f.m_GetMemoryProperties && f.m_CreateImage && f.m_DestroyImage &&
                           f.m_GetImageMemoryRequirements && f.m_AllocateMemory && f.m_FreeMemory && f.m_BindImageMemory && f.m_CmdPipelineBarrier &&
                           f.m_CmdCopyImage;
    if (!bComplete)
      m_Functions = {};
    return bComplete;
  }

  bool plFSRFrameGenerationVKImpl::IsSupported(plGALDevice& ref_device)
  {
    PL_LOCK(m_Mutex);

    const plGALVulkanDeviceInfo* pInfo = plGALVulkanNativeHooks::GetDeviceInfo();
    if (pInfo == nullptr)
      return false;

    // The swap chain's own queues only exist when the hook was registered before the device was created.
    static bool s_bReported = false;
    const plGALVulkanHookQueues queues = plGALVulkanNativeHooks::GetHookQueues(&m_Hook);
    if (queues.m_uiGraphicsQueueCount + queues.m_uiComputeQueueCount < 3)
    {
      if (!s_bReported)
        plLog::Warning("FSR: Vulkan frame generation needs three queues of its own, which the device was created without. Load the FSR plugin before the renderer starts.");
      s_bReported = true;
      return false;
    }

    if (!LoadRuntime() || !LoadFunctions(*pInfo))
      return false;

    const plGALNativeDevice native = ref_device.GetNativeDevice();

    uint64_t uiVersionCount = 0;
    ffxQueryDescGetVersions query = {};
    query.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    query.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
    query.device = native.m_pAdapter;
    query.outputCount = &uiVersionCount;
    return m_Runtime.GetFunctions().m_Query(nullptr, &query.header) == FFX_API_RETURN_OK && uiVersionCount > 0;
  }

  void plFSRFrameGenerationVKImpl::Configure(bool bEnabled)
  {
    PL_LOCK(m_Mutex);

    m_bEnabled = bEnabled;

    // Turning frame generation off re-creates the swap chain, which destroys the contexts. Until then the swap chain
    // only presents the rendered frames.
    if (!m_bEnabled)
      ConfigureDisabled();
  }

  void plFSRFrameGenerationVKImpl::ConfigureDisabled()
  {
    if (m_pFrameGenerationContext == nullptr || m_SwapChain == VK_NULL_HANDLE)
      return;

    ffxConfigureDescFrameGeneration config = {};
    config.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    config.swapChain = m_SwapChain;
    config.frameGenerationEnabled = false;
    config.frameID = m_uiLastFrameId;
    m_Runtime.GetFunctions().m_Configure(&m_pFrameGenerationContext->m_Context, &config.header);
  }

  bool plFSRFrameGenerationVKImpl::CreateSwapChain(const plGALVulkanSwapChainCreateInfo& info, plGALVulkanSwapChainFunctions& inout_functions, void*& out_pSwapChain)
  {
    plGALNativeSwapChainCreateInfo ownerInfo;
    ownerInfo.m_Api = plGALNativeApi::Vulkan;
    ownerInfo.m_pSwapChain = info.m_pSwapChain;
    ownerInfo.m_pWindowHandle = info.m_pWindowHandle;
    if (!plFrameGenerationRegistry::ShouldOwnSwapChain(m_pOwner, ownerInfo))
      return false;

    PL_LOCK(m_Mutex);

    // Only one window presents generated frames.
    if (m_SwapChainContext != nullptr || info.m_pDevice == nullptr)
      return false;

    const plGALVulkanDeviceInfo& device = *info.m_pDevice;
    if (!LoadRuntime() || !LoadFunctions(device))
      return false;

    VkDevice vkDevice = static_cast<VkDevice>(device.m_pDevice);
    VkPhysicalDevice physicalDevice = static_cast<VkPhysicalDevice>(device.m_pPhysicalDevice);
    VkSurfaceKHR surface = static_cast<VkSurfaceKHR>(info.m_pSurface);

    // The extra queues the hook asked for: async compute prefers the compute family, present needs present support for
    // this surface, image acquire takes what is left.
    struct Candidate
    {
      PL_DECLARE_POD_TYPE();

      plUInt32 m_uiFamily;
      plUInt32 m_uiIndex;
    };
    const plGALVulkanHookQueues queues = plGALVulkanNativeHooks::GetHookQueues(&m_Hook);
    plHybridArray<Candidate, 8> candidates;
    for (plUInt32 i = 0; i < queues.m_uiComputeQueueCount; ++i)
      candidates.PushBack({queues.m_uiComputeQueueFamily, queues.m_uiComputeQueueIndex + i});
    for (plUInt32 i = 0; i < queues.m_uiGraphicsQueueCount; ++i)
      candidates.PushBack({queues.m_uiGraphicsQueueFamily, queues.m_uiGraphicsQueueIndex + i});

    auto Take = [&](bool bNeedsPresent, bool bPreferGraphics, VkQueueInfoFFXAPI& out_queue) -> bool
    {
      plInt32 iBest = -1;
      for (plUInt32 i = 0; i < candidates.GetCount(); ++i)
      {
        VkBool32 bPresent = VK_TRUE;
        if (bNeedsPresent && m_Functions.m_GetSurfaceSupport(physicalDevice, candidates[i].m_uiFamily, surface, &bPresent) != VK_SUCCESS)
          bPresent = VK_FALSE;
        if (!bPresent)
          continue;

        const bool bGraphics = candidates[i].m_uiFamily == device.m_uiGraphicsQueueFamily;
        if (iBest < 0 || bGraphics == bPreferGraphics)
        {
          iBest = static_cast<plInt32>(i);
          if (bGraphics == bPreferGraphics)
            break;
        }
      }
      if (iBest < 0)
        return false;

      out_queue = {};
      m_Functions.m_GetDeviceQueue(vkDevice, candidates[iBest].m_uiFamily, candidates[iBest].m_uiIndex, &out_queue.queue);
      out_queue.familyIndex = candidates[iBest].m_uiFamily;
      candidates.RemoveAtAndCopy(iBest);
      return true;
    };

    ffxCreateContextDescFrameGenerationSwapChainVK createDesc = {};
    createDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FGSWAPCHAIN_VK;
    createDesc.physicalDevice = physicalDevice;
    createDesc.device = vkDevice;
    createDesc.createInfo = *static_cast<const VkSwapchainCreateInfoKHR*>(info.m_pCreateInfo);
    createDesc.allocator = nullptr;
    createDesc.gameQueue.queue = static_cast<VkQueue>(device.m_pGraphicsQueue);
    createDesc.gameQueue.familyIndex = device.m_uiGraphicsQueueFamily;

    if (!Take(true, true, createDesc.presentQueue) || !Take(false, false, createDesc.asyncComputeQueue) || !Take(false, false, createDesc.imageAcquireQueue))
    {
      plLog::Error("FSR: the device has no free queue to present generated frames from; the window keeps its own swap chain.");
      return false;
    }

    VkSwapchainKHR swapChain = VK_NULL_HANDLE;
    createDesc.swapchain = &swapChain;

    ffxCreateContextDescFrameGenerationSwapChainVersionVK versionDesc = {};
    versionDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_VK;
    versionDesc.version = FFX_FRAMEGENERATION_SWAPCHAIN_VK_VERSION;
    createDesc.header.pNext = &versionDesc.header;

    ffxReturnCode_t result = m_Runtime.GetFunctions().m_CreateContext(&m_SwapChainContext, &createDesc.header, nullptr);
    if (result != FFX_API_RETURN_OK || swapChain == VK_NULL_HANDLE)
    {
      plLog::Error("FSR: creating the Vulkan frame generation swap chain failed (error {}).", result);
      if (m_SwapChainContext != nullptr)
        m_Runtime.GetFunctions().m_DestroyContext(&m_SwapChainContext, nullptr);
      m_SwapChainContext = nullptr;
      return false;
    }

    ffxQueryDescSwapchainReplacementFunctionsVK replacement = {};
    replacement.header.type = FFX_API_QUERY_DESC_TYPE_FGSWAPCHAIN_FUNCTIONS_VK;
    result = m_Runtime.GetFunctions().m_Query(&m_SwapChainContext, &replacement.header);
    if (result != FFX_API_RETURN_OK || replacement.pOutDestroySwapchainFFXAPI == nullptr || replacement.pOutAcquireNextImageKHR == nullptr ||
        replacement.pOutQueuePresentKHR == nullptr || replacement.pOutGetSwapchainImagesKHR == nullptr)
    {
      plLog::Error("FSR: the Vulkan frame generation swap chain has no replacement functions (error {}).", result);
      m_Runtime.GetFunctions().m_DestroyContext(&m_SwapChainContext, nullptr);
      m_SwapChainContext = nullptr;
      if (replacement.pOutDestroySwapchainFFXAPI != nullptr)
        replacement.pOutDestroySwapchainFFXAPI(vkDevice, swapChain, nullptr, nullptr);
      return false;
    }

    s_pfnDestroySwapchainFFX = replacement.pOutDestroySwapchainFFXAPI;
    inout_functions.m_pfnDestroySwapchainKHR = reinterpret_cast<void*>(&DestroySwapchainFFX);
    inout_functions.m_pfnGetSwapchainImagesKHR = reinterpret_cast<void*>(replacement.pOutGetSwapchainImagesKHR);
    inout_functions.m_pfnAcquireNextImageKHR = reinterpret_cast<void*>(replacement.pOutAcquireNextImageKHR);
    inout_functions.m_pfnQueuePresentKHR = reinterpret_cast<void*>(replacement.pOutQueuePresentKHR);
    if (inout_functions.m_pfnSetHdrMetadataEXT != nullptr && replacement.pOutSetHdrMetadataEXT != nullptr)
      inout_functions.m_pfnSetHdrMetadataEXT = reinterpret_cast<void*>(replacement.pOutSetHdrMetadataEXT);

    m_SwapChain = swapChain;
    m_BackBufferFormat = createDesc.createInfo.imageFormat;
    out_pSwapChain = swapChain;

    plLog::Info("FSR: Vulkan frame generation swap chain created (present queue family {}, async compute family {}).", createDesc.presentQueue.familyIndex, createDesc.asyncComputeQueue.familyIndex);
    return true;
  }

  void plFSRFrameGenerationVKImpl::OnSwapChainDestroying(void* pNativeSwapChain)
  {
    PL_LOCK(m_Mutex);

    if (m_SwapChainContext == nullptr || static_cast<VkSwapchainKHR>(pNativeSwapChain) != m_SwapChain)
      return;

    // The engine destroys the swap chain itself right after this, through DestroySwapchainFFX.
    DestroyContexts();
  }

  void plFSRFrameGenerationVKImpl::WaitForPresents()
  {
    if (m_SwapChainContext == nullptr)
      return;

    ffxDispatchDescFrameGenerationSwapChainWaitForPresentsVK wait = {};
    wait.header.type = FFX_API_DISPATCH_DESC_TYPE_FGSWAPCHAIN_WAIT_FOR_PRESENTS_VK;
    m_Runtime.GetFunctions().m_Dispatch(&m_SwapChainContext, &wait.header);
  }

  void plFSRFrameGenerationVKImpl::DestroyContexts()
  {
    WaitForPresents();
    ConfigureDisabled();

    // The engine waits for the GPU before it destroys the swap chain or the device, so no command buffer uses the contexts.
    DestroyContext(m_pFrameGenerationContext);
    m_pFrameGenerationContext = nullptr;

    for (const RetiredContext& retired : m_RetiredContexts)
      DestroyContext(retired.m_pContext);
    m_RetiredContexts.Clear();

    for (Image& image : m_HudlessCopies)
      DestroyImage(image);
    ReleaseRetired(0, true);

    // The swap chain context goes before the swap chain; the engine destroys the swap chain after this.
    if (m_SwapChainContext != nullptr)
      m_Runtime.GetFunctions().m_DestroyContext(&m_SwapChainContext, nullptr);
    m_SwapChainContext = nullptr;
    m_SwapChain = VK_NULL_HANDLE;
    m_uiContextWidth = 0;
    m_uiContextHeight = 0;
    m_ContextHudlessFormat = VK_FORMAT_UNDEFINED;
  }

  void plFSRFrameGenerationVKImpl::ReleaseRetired(plUInt64 uiFrameId, bool bAll)
  {
    for (plUInt32 i = m_RetiredImages.GetCount(); i-- > 0;)
    {
      // Frames in flight may still read a retired copy.
      if (bAll || m_RetiredImages[i].m_uiFrameId + s_uiRetireFrames <= uiFrameId)
      {
        DestroyImage(m_RetiredImages[i].m_Image);
        m_RetiredImages.RemoveAtAndSwap(i);
      }
    }

    bool bWaited = false;
    for (plUInt32 i = m_RetiredContexts.GetCount(); i-- > 0;)
    {
      if (!bAll && m_RetiredContexts[i].m_uiFrameId + s_uiRetireFrames > uiFrameId)
        continue;

      // The present thread may still generate a frame with the retired context.
      if (!bWaited)
      {
        WaitForPresents();
        bWaited = true;
      }

      DestroyContext(m_RetiredContexts[i].m_pContext);
      m_RetiredContexts.RemoveAtAndSwap(i);
    }
  }

  void plFSRFrameGenerationVKImpl::DestroyContext(Context* pContext)
  {
    if (pContext == nullptr)
      return;

    if (pContext->m_Context != nullptr)
      m_Runtime.GetFunctions().m_DestroyContext(&pContext->m_Context, nullptr);
    PL_DEFAULT_DELETE(pContext);
  }

  bool plFSRFrameGenerationVKImpl::CreateImage(plUInt32 uiWidth, plUInt32 uiHeight, VkFormat format, Image& out_image)
  {
    out_image = {};

    VkDevice device = static_cast<VkDevice>(m_pDeviceInfo->m_pDevice);

    // The swap chain reads the copy on its own queues, so the image is shared between the families.
    const plUInt32 families[2] = {m_pDeviceInfo->m_uiGraphicsQueueFamily, m_pDeviceInfo->m_uiExtraComputeQueueFamily};
    const bool bConcurrent = families[0] != families[1];

    VkImageCreateInfo createInfo = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    createInfo.imageType = VK_IMAGE_TYPE_2D;
    createInfo.format = format;
    createInfo.extent = {uiWidth, uiHeight, 1};
    createInfo.mipLevels = 1;
    createInfo.arrayLayers = 1;
    createInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    createInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    createInfo.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    createInfo.sharingMode = bConcurrent ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
    createInfo.queueFamilyIndexCount = bConcurrent ? 2 : 0;
    createInfo.pQueueFamilyIndices = bConcurrent ? families : nullptr;
    createInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    if (m_Functions.m_CreateImage(device, &createInfo, nullptr, &out_image.m_Image) != VK_SUCCESS)
    {
      out_image = {};
      return false;
    }

    VkMemoryRequirements requirements = {};
    m_Functions.m_GetImageMemoryRequirements(device, out_image.m_Image, &requirements);

    VkPhysicalDeviceMemoryProperties properties = {};
    m_Functions.m_GetMemoryProperties(static_cast<VkPhysicalDevice>(m_pDeviceInfo->m_pPhysicalDevice), &properties);

    plUInt32 uiMemoryType = plMath::MaxValue<plUInt32>();
    for (plUInt32 i = 0; i < properties.memoryTypeCount; ++i)
    {
      if ((requirements.memoryTypeBits & (1u << i)) != 0 && (properties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0)
      {
        uiMemoryType = i;
        break;
      }
    }

    VkMemoryAllocateInfo allocateInfo = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocateInfo.allocationSize = requirements.size;
    allocateInfo.memoryTypeIndex = uiMemoryType;
    if (uiMemoryType == plMath::MaxValue<plUInt32>() || m_Functions.m_AllocateMemory(device, &allocateInfo, nullptr, &out_image.m_Memory) != VK_SUCCESS ||
        m_Functions.m_BindImageMemory(device, out_image.m_Image, out_image.m_Memory, 0) != VK_SUCCESS)
    {
      DestroyImage(out_image);
      return false;
    }
    return true;
  }

  void plFSRFrameGenerationVKImpl::DestroyImage(Image& ref_image)
  {
    if (m_pDeviceInfo != nullptr && m_Functions.m_DestroyImage != nullptr)
    {
      VkDevice device = static_cast<VkDevice>(m_pDeviceInfo->m_pDevice);
      if (ref_image.m_Image != VK_NULL_HANDLE)
        m_Functions.m_DestroyImage(device, ref_image.m_Image, nullptr);
      if (ref_image.m_Memory != VK_NULL_HANDLE)
        m_Functions.m_FreeMemory(device, ref_image.m_Memory, nullptr);
    }
    ref_image = {};
  }

  void plFSRFrameGenerationVKImpl::RetireFrameGenerationContext(plUInt64 uiFrameId)
  {
    if (m_pFrameGenerationContext != nullptr)
    {
      ConfigureDisabled();
      m_RetiredContexts.PushBack({m_pFrameGenerationContext, uiFrameId});
      m_pFrameGenerationContext = nullptr;
    }

    for (Image& image : m_HudlessCopies)
    {
      if (image.m_Image != VK_NULL_HANDLE)
        m_RetiredImages.PushBack({image, uiFrameId});
      image = {};
    }
  }

  bool plFSRFrameGenerationVKImpl::EnsureFrameGenerationContext(plUInt32 uiWidth, plUInt32 uiHeight, VkFormat hudlessFormat, plUInt64 uiFrameId)
  {
    if (m_pFrameGenerationContext != nullptr && m_uiContextWidth == uiWidth && m_uiContextHeight == uiHeight &&
        m_ContextHudlessFormat == hudlessFormat && m_bContextDepthInverted == m_bDepthInverted)
      return true;

    RetireFrameGenerationContext(uiFrameId);

    ffxCreateContextDescFrameGeneration createDesc = {};
    createDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
    createDesc.flags = 0;
    if (m_bDepthInverted)
      createDesc.flags |= FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED;
    if (m_BackBufferFormat == VK_FORMAT_R16G16B16A16_SFLOAT)
      createDesc.flags |= FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE;
    createDesc.displaySize = {uiWidth, uiHeight};
    createDesc.maxRenderSize = {uiWidth, uiHeight};
    createDesc.backBufferFormat = ffxApiGetSurfaceFormatVK(m_BackBufferFormat);

    ffxCreateContextDescFrameGenerationVersion versionDesc = {};
    versionDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;
    versionDesc.version = FFX_FRAMEGENERATION_VERSION;

    ffxCreateContextDescFrameGenerationHudless hudlessDesc = {};
    hudlessDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_HUDLESS;
    hudlessDesc.hudlessBackBufferFormat = ffxApiGetSurfaceFormatVK(hudlessFormat);

    ffxCreateBackendVKDesc backendDesc = {};
    backendDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
    backendDesc.deviceContext.vkDevice = static_cast<VkDevice>(m_pDeviceInfo->m_pDevice);
    backendDesc.deviceContext.vkPhysicalDevice = static_cast<VkPhysicalDevice>(m_pDeviceInfo->m_pPhysicalDevice);
    backendDesc.deviceContext.vkDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(m_pDeviceInfo->m_pfnGetDeviceProcAddr);

    createDesc.header.pNext = &versionDesc.header;
    versionDesc.header.pNext = &hudlessDesc.header;
    hudlessDesc.header.pNext = &backendDesc.header;

    Context* pContext = PL_DEFAULT_NEW(Context);
    pContext->m_pImpl = this;

    const ffxReturnCode_t result = m_Runtime.GetFunctions().m_CreateContext(&pContext->m_Context, &createDesc.header, nullptr);
    if (result != FFX_API_RETURN_OK)
    {
      plLog::Error("FSR: creating the Vulkan frame generation context failed (error {}).", result);
      pContext->m_Context = nullptr;
      DestroyContext(pContext);
      return false;
    }

    m_pFrameGenerationContext = pContext;

    for (Image& image : m_HudlessCopies)
    {
      if (!CreateImage(uiWidth, uiHeight, hudlessFormat, image))
      {
        plLog::Error("FSR: creating the HUD-less copies for Vulkan frame generation failed.");
        RetireFrameGenerationContext(uiFrameId);
        return false;
      }
    }

    plLog::Info("FSR: Vulkan frame generation context created at frame {} ({}x{}, HUD-less format {}).", uiFrameId, uiWidth, uiHeight, static_cast<plUInt32>(hudlessFormat));

    m_uiContextWidth = uiWidth;
    m_uiContextHeight = uiHeight;
    m_ContextHudlessFormat = hudlessFormat;
    m_bContextDepthInverted = m_bDepthInverted;
    return true;
  }

  ffxReturnCode_t plFSRFrameGenerationVKImpl::DispatchFrameGeneration(ffxDispatchDescFrameGeneration* pParams, void* pUserContext)
  {
    // Called on the swap chain's present thread with the context the frame was configured with.
    Context* pContext = static_cast<Context*>(pUserContext);
    return pContext->m_pImpl->m_Runtime.GetFunctions().m_Dispatch(&pContext->m_Context, &pParams->header);
  }

  void plFSRFrameGenerationVKImpl::ExecuteSceneInputs(plGALCommandEncoder& ref_encoder, const plFrameGenerationSceneParams& params)
  {
    PL_LOCK(m_Mutex);

    if (!m_bEnabled || m_SwapChainContext == nullptr)
      return;

    m_bDepthInverted = params.m_bDepthInverted;

    // The context is created by the first HUD-less image, which tells its format.
    if (m_pFrameGenerationContext == nullptr || m_bContextDepthInverted != m_bDepthInverted || m_uiContextWidth != params.m_uiDisplayWidth ||
        m_uiContextHeight != params.m_uiDisplayHeight)
      return;

    plGALDevice* pDevice = plGALDevice::GetDefaultDevice();

    plGALNativeTexture depth;
    plGALNativeTexture velocity;
    if (pDevice->GetNativeTexture(params.m_hDepth, depth).Failed() || pDevice->GetNativeTexture(params.m_hVelocity, velocity).Failed())
      return;

    void* pCommandBuffer = pDevice->BeginNativeCommands(ref_encoder);
    if (pCommandBuffer == nullptr)
      return;

    ffxDispatchDescFrameGenerationPrepareV2 prepare = {};
    prepare.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
    prepare.frameID = params.m_uiFrameId;
    prepare.flags = 0;
    prepare.commandList = pCommandBuffer;
    prepare.renderSize = {params.m_uiInputWidth, params.m_uiInputHeight};
    prepare.jitterOffset = {params.m_vJitterPixels.x, params.m_vJitterPixels.y};
    // The engine's velocity is current minus previous in UV units; FSR wants the pixel offset to the previous position.
    prepare.motionVectorScale = {-static_cast<float>(params.m_uiInputWidth), -static_cast<float>(params.m_uiInputHeight)};
    prepare.frameTimeDelta = params.m_fDeltaTimeMs;
    prepare.reset = params.m_bReset;
    prepare.cameraNear = params.m_fCameraNear;
    prepare.cameraFar = params.m_fCameraFar;
    prepare.cameraFovAngleVertical = params.m_fCameraFovVertical;
    prepare.viewSpaceToMetersFactor = 1.0f;
    prepare.depth = plFSRGetResourceVK(depth, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    prepare.motionVectors = plFSRGetResourceVK(velocity, FFX_API_RESOURCE_STATE_COMPUTE_READ);

    const plVec3 vectors[4] = {params.m_vCameraPosition, params.m_vCameraUp, params.m_vCameraRight, params.m_vCameraForward};
    float* targets[4] = {prepare.cameraPosition, prepare.cameraUp, prepare.cameraRight, prepare.cameraForward};
    for (plUInt32 i = 0; i < 4; ++i)
    {
      targets[i][0] = vectors[i].x;
      targets[i][1] = vectors[i].y;
      targets[i][2] = vectors[i].z;
    }

    const ffxReturnCode_t result = m_Runtime.GetFunctions().m_Dispatch(&m_pFrameGenerationContext->m_Context, &prepare.header);
    pDevice->EndNativeCommands(ref_encoder);

    if (result != FFX_API_RETURN_OK)
      plLog::Warning("FSR: the Vulkan frame generation prepare pass failed (error {}).", result);
    else
      m_pFrameGenerationContext->m_uiPreparedFrameId = params.m_uiFrameId;
  }

  void plFSRFrameGenerationVKImpl::ExecuteHudless(plGALCommandEncoder& ref_encoder, const plFrameGenerationHudlessParams& params)
  {
    PL_LOCK(m_Mutex);

    if (!m_bEnabled || m_SwapChainContext == nullptr)
      return;

    ReleaseRetired(params.m_uiFrameId, false);

    plGALDevice* pDevice = plGALDevice::GetDefaultDevice();

    plGALNativeTexture hudless;
    plGALNativeTextureDetails hudlessDetails;
    if (pDevice->GetNativeTexture(params.m_hHudless, hudless).Failed() || hudless.m_pResource == nullptr ||
        pDevice->GetNativeTextureDetails(params.m_hHudless, 0, hudlessDetails).Failed())
      return;

    const VkFormat hudlessFormat = static_cast<VkFormat>(hudless.m_uiNativeFormat);
    if (!EnsureFrameGenerationContext(params.m_uiWidth, params.m_uiHeight, hudlessFormat, params.m_uiFrameId))
      return;

    VkCommandBuffer commandBuffer = static_cast<VkCommandBuffer>(pDevice->BeginNativeCommands(ref_encoder));
    if (commandBuffer == VK_NULL_HANDLE)
      return;

    VkImage source = static_cast<VkImage>(hudless.m_pResource);
    const VkImageLayout sourceLayout = static_cast<VkImageLayout>(hudlessDetails.m_uiShaderReadLayout);
    Image& copy = m_HudlessCopies[params.m_uiFrameId % s_uiHudlessCopies];

    const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    // The render graph leaves the HUD-less image in its shader read layout.
    VkImageMemoryBarrier barriers[2] = {{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}, {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}};
    barriers[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barriers[0].oldLayout = sourceLayout;
    barriers[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barriers[0].image = source;
    barriers[1].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barriers[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barriers[1].oldLayout = copy.m_bInitialized ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    barriers[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barriers[1].image = copy.m_Image;
    for (VkImageMemoryBarrier& barrier : barriers)
    {
      barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      barrier.subresourceRange = range;
    }
    m_Functions.m_CmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers);

    VkImageCopy region = {};
    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.extent = {params.m_uiWidth, params.m_uiHeight, 1};
    m_Functions.m_CmdCopyImage(commandBuffer, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, copy.m_Image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    barriers[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barriers[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barriers[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barriers[0].newLayout = sourceLayout;
    barriers[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barriers[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barriers[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barriers[1].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    m_Functions.m_CmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers);
    copy.m_bInitialized = true;

    pDevice->EndNativeCommands(ref_encoder);

    plGALNativeTexture copyTexture = hudless;
    copyTexture.m_pResource = copy.m_Image;
    copyTexture.m_uiWidth = params.m_uiWidth;
    copyTexture.m_uiHeight = params.m_uiHeight;
    copyTexture.m_uiMipLevels = 1;
    copyTexture.m_uiArraySize = 1;
    copyTexture.m_bUnorderedAccess = false;
    copyTexture.m_bDepth = false;

    ffxConfigureDescFrameGeneration config = {};
    config.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    config.swapChain = m_SwapChain;
    config.presentCallback = nullptr;
    config.presentCallbackUserContext = nullptr;
    config.frameGenerationCallback = &plFSRFrameGenerationVKImpl::DispatchFrameGeneration;
    config.frameGenerationCallbackUserContext = m_pFrameGenerationContext;
    // A context created by this HUD-less image has not prepared the frame, so this frame is presented without a
    // generated one.
    config.frameGenerationEnabled = m_pFrameGenerationContext->m_uiPreparedFrameId == params.m_uiFrameId;
    config.allowAsyncWorkloads = false;
    config.HUDLessColor = plFSRGetResourceVK(copyTexture, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    config.flags = 0;
    config.onlyPresentGenerated = false;
    config.generationRect = {0, 0, static_cast<int32_t>(params.m_uiWidth), static_cast<int32_t>(params.m_uiHeight)};
    config.frameID = params.m_uiFrameId;

    const ffxReturnCode_t result = m_Runtime.GetFunctions().m_Configure(&m_pFrameGenerationContext->m_Context, &config.header);
    if (result != FFX_API_RETURN_OK)
      plLog::Warning("FSR: configuring Vulkan frame generation failed (error {}).", result);

    m_uiLastFrameId = params.m_uiFrameId;
  }

  void plFSRFrameGenerationVKImpl::AddStats(plFrameGenerationStats& ref_stats) const
  {
    PL_LOCK(m_Mutex);

    ref_stats.m_bActive = m_bEnabled && m_pFrameGenerationContext != nullptr;
    ref_stats.m_uiPresentedPerFrame = ref_stats.m_bActive ? 2 : 1;

    if (m_pFrameGenerationContext != nullptr)
    {
      FfxApiEffectMemoryUsage usage = {};
      ffxQueryDescFrameGenerationGetGPUMemoryUsage query = {};
      query.header.type = FFX_API_QUERY_DESC_TYPE_FRAMEGENERATION_GPU_MEMORY_USAGE;
      query.gpuMemoryUsageFrameGeneration = &usage;

      ffxContext context = m_pFrameGenerationContext->m_Context;
      if (m_Runtime.GetFunctions().m_Query(&context, &query.header) == FFX_API_RETURN_OK)
        ref_stats.m_uiVRAMBytes += usage.totalUsageInBytes;
    }

    if (m_SwapChainContext != nullptr)
    {
      FfxApiEffectMemoryUsage usage = {};
      ffxQueryFrameGenerationSwapChainGetGPUMemoryUsageVK query = {};
      query.header.type = FFX_API_QUERY_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_GPU_MEMORY_USAGE_VK;
      query.gpuMemoryUsageFrameGenerationSwapchain = &usage;

      ffxContext context = m_SwapChainContext;
      if (m_Runtime.GetFunctions().m_Query(&context, &query.header) == FFX_API_RETURN_OK)
        ref_stats.m_uiVRAMBytes += usage.totalUsageInBytes;
    }
  }

  void plFSRFrameGenerationVKImpl::Shutdown()
  {
    PL_LOCK(m_Mutex);
    DestroyContexts();
    m_Functions = {};
    m_pDeviceInfo = nullptr;
    m_Runtime.Unload();
  }
} // namespace

plUniquePtr<plFSRFrameGenerationVK> plFSRFrameGenerationVK::Create(const plFrameGenerationBackend* pOwner)
{
  return PL_DEFAULT_NEW(plFSRFrameGenerationVKImpl, pOwner);
}

PL_STATICLINK_FILE(FSRPlugin, FSRPlugin_FSRFrameGenerationVK);
