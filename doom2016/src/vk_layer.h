#pragma once
// The add-on sits below ReShade like a Vulkan layer (vk_layer.cpp). This is what that half knows about the
// game's device; the core gets it through Host::layer.
#include <vulkan/vulkan.h>
#include <atomic>
#include <cstdint>
#include <vector>

namespace d16 {
struct LayerInfo {
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	// The next layer's entry points: calls made through them are not seen by ReShade.
	PFN_vkGetInstanceProcAddr instance_proc;
	PFN_vkGetDeviceProcAddr device_proc;
	// Set layout `set` the game made a pipeline layout from, or null.
	VkDescriptorSetLayout (*set_layout)(VkPipelineLayout layout, uint32_t set);
	// The bindings of such a layout. Valid while the game keeps the layout.
	const std::vector<VkDescriptorSetLayoutBinding> *(*set_bindings)(VkDescriptorSetLayout layout);
	// Called before the game's render pass begins; may change the area. `size` is the framebuffer's.
	std::atomic<void (*)(VkCommandBuffer cmd, VkRenderPassBeginInfo &info, VkExtent2D size)> *begin_pass;
	bool dlss_extensions; // every extension DLSS asks for was enabled on this device
};
}
