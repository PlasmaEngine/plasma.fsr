#pragma once

#include <Foundation/Types/UniquePtr.h>
#include <RendererCore/FrameGeneration/FrameGeneration.h>

class plGALCommandEncoder;
class plGALDevice;

/// \brief AMD FSR Frame Generation on Vulkan, behind the FSR frame generation backend.
///
/// The FidelityFX frame generation swap chain replaces the window's VkSwapchainKHR through a plGALVulkanNativeHook and
/// hands the engine its replacement acquire, present and image functions. It needs three queues of its own (async
/// compute, present, image acquire), which the hook asks for while the engine creates the device; the plugin therefore
/// has to be loaded before the renderer starts. Kept in its own translation unit so the FidelityFX Vulkan headers stay
/// out of the D3D12 code.
class plFSRFrameGenerationVK
{
public:
  virtual ~plFSRFrameGenerationVK() = default;

  /// \brief Registers the Vulkan hook. pOwner is the backend plFrameGenerationRegistry::ShouldOwnSwapChain asks about.
  static plUniquePtr<plFSRFrameGenerationVK> Create(const plFrameGenerationBackend* pOwner);

  virtual bool IsSupported(plGALDevice& ref_device) = 0;
  virtual void Configure(bool bEnabled) = 0;
  virtual void ExecuteSceneInputs(plGALCommandEncoder& ref_encoder, const plFrameGenerationSceneParams& params) = 0;
  virtual void ExecuteHudless(plGALCommandEncoder& ref_encoder, const plFrameGenerationHudlessParams& params) = 0;
  virtual void AddStats(plFrameGenerationStats& ref_stats) const = 0;
  virtual void Shutdown() = 0;
};
