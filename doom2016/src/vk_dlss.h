#pragma once
// DLSS inside the game's own Vulkan command buffer. All calls go to the layer below ReShade.
#include "vk_layer.h"
#include "vk_shaders.h"
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_vk.h>
#include <nvsdk_ngx_helpers.h>
#include <nvsdk_ngx_helpers_vk.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <string>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

namespace d16::vk {
void log(const char *fmt, ...);

struct Resolve {
	VkImageView color, depth, velocity; // as the game's resolve samples them
	VkImageView dest;                   // the resolved image, a colour attachment
	VkFormat dest_format;
	uint32_t width, height;             // what the game rendered, from the top left of its images
	uint32_t out_width, out_height;     // the size of those images
	float prev[3][4], low[7][4], jitter[2];
};

struct Dlss {
	const LayerInfo *layer = nullptr;
	NVSDK_NGX_Parameter *parameters = nullptr;
	NVSDK_NGX_Handle *feature = nullptr;
	bool started = false, tried = false, failed = false;
	int available = 0;
	unsigned model = 0, created_model = 0;
	uint64_t last_eval = 0, evaluations = 0;
	uint32_t width = 0, height = 0, out_width = 0, out_height = 0;

#define D16_VK(X) X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) X(AllocateMemory) X(FreeMemory) X(BindImageMemory) \
	X(CreateImageView) X(DestroyImageView) X(CreateSampler) X(DestroySampler) X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) \
	X(CreatePipelineLayout) X(DestroyPipelineLayout) X(CreateShaderModule) X(DestroyShaderModule) X(CreateComputePipelines) \
	X(CreateGraphicsPipelines) X(DestroyPipeline) X(CreateRenderPass) X(DestroyRenderPass) X(CreateFramebuffer) X(DestroyFramebuffer) \
	X(CmdPipelineBarrier) X(CmdBindPipeline) X(CmdPushConstants) X(CmdPushDescriptorSetKHR) X(CmdDispatch) X(CmdBeginRenderPass) \
	X(CmdEndRenderPass) X(CmdDraw) X(CmdSetViewport) X(CmdSetScissor) X(DeviceWaitIdle) \
	X(CreateDescriptorPool) X(ResetDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(CreateBuffer) X(GetBufferMemoryRequirements) \
	X(BindBufferMemory) X(MapMemory) X(CmdBindDescriptorSets) X(CmdDrawIndexed) \
	X(DestroyBuffer) X(CmdCopyImageToBuffer) X(CreateQueryPool) X(DestroyQueryPool) X(CmdResetQueryPool) X(CmdWriteTimestamp) X(GetQueryPoolResults)
#define X(name) PFN_vk##name name = nullptr;
	D16_VK(X)
#undef X

	struct Image { VkImage image{}; VkDeviceMemory memory{}; VkImageView view{}; VkFormat format{}; uint32_t width = 0, height = 0; } color, depth, motion, output, full, across, fitted; // full: the picture for the passes after the resolve, in Super Resolution
	struct Frame { VkImageView view; VkFramebuffer handle; uint32_t width, height; };
	std::vector<Frame> frames;
	inline static std::mutex frames_mutex; // views are destroyed on other threads
	uint64_t resets = 0, uneven = 0; // uneven: the frame counter did not advance by one between two evaluations
	// GPU time of the inputs, DLSS and the write-back: 4 time stamps for each of the last kTimed evaluations.
	static constexpr uint32_t kTimed = 8;
	VkQueryPool queries{};
	float tick_ns = 0, ms[3] = {};
	void stamp(VkCommandBuffer cmd, uint32_t i) {
		if (!queries) return;
		const uint32_t first = uint32_t(evaluations % kTimed) * 4;
		if (!i) {
			uint64_t t[4];
			if (evaluations >= kTimed && GetQueryPoolResults(layer->device, queries, first, 4, sizeof(t), t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
				for (int k = 0; k < 3; ++k) { const float now = float(t[k + 1] - t[k]) * tick_ns * 1e-6f; ms[k] = ms[k] ? ms[k] * 0.95f + now * 0.05f : now; }
			CmdResetQueryPool(cmd, queries, first, 4);
		}
		CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, first + i);
	}
	VkSampler sampler{};
	VkDescriptorSetLayout inputs_set{}, result_set{}, small_set{};
	VkPipelineLayout inputs_layout{}, result_layout{};
	VkPipelineLayout small_layout{};
	VkPipeline inputs_pipeline{}, result_pipeline{}, stretch_pipeline{}, ao_depth_pipeline{}, down_pipeline{};
	// Supersampling: DLSS writes a picture larger than the screen, which is then scaled down to it.
	float supersample = 1; uint32_t super_width = 0, super_height = 0;
	VkRenderPass pass{};
	VkFormat pass_format{};
	VkPhysicalDeviceMemoryProperties memory_types{};

	bool check(VkResult result, const char *what) {
		if (result == VK_SUCCESS) return true;
		log("Vulkan DLSS: %s failed (%d)", what, int(result)); failed = true; return false;
	}
	void start(const LayerInfo *info, const wchar_t *dir) {
		if (tried) return;
		tried = true; layer = info;
		if (!layer) { log("Vulkan: the device was made without the add-on; DLSS cannot run"); return; }
		if (!layer->dlss_extensions) { log("Vulkan: the DLSS extensions could not be enabled"); return; }
		const wchar_t *paths[]{ dir };
		NVSDK_NGX_FeatureCommonInfo common{};
		common.PathListInfo.Path = paths; common.PathListInfo.Length = 1;
		const auto result = NVSDK_NGX_VULKAN_Init_with_ProjectID("7c1e2f64-5b0d-4d1b-9a7e-2f3f6d0c8e16", NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0",
			dir, layer->instance, layer->physical, layer->device, layer->instance_proc, layer->device_proc, &common);
		started = NVSDK_NGX_SUCCEED(result);
		const auto capability = started ? NVSDK_NGX_VULKAN_GetCapabilityParameters(&parameters) : result;
		if (parameters) parameters->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &available);
		log("Vulkan NGX init=0x%08x capability=0x%08x DLSS available=%d", result, capability, available);
		if (!available) return;
#define X(name) name = reinterpret_cast<PFN_vk##name>(layer->device_proc(layer->device, "vk" #name)); if (!name) { log("Vulkan DLSS: vk" #name " missing"); failed = true; }
		D16_VK(X)
#undef X
		const auto memory = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(layer->instance_proc(layer->instance, "vkGetPhysicalDeviceMemoryProperties"));
		if (!memory) failed = true; else memory(layer->physical, &memory_types);
		const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(layer->instance_proc(layer->instance, "vkGetPhysicalDeviceProperties"));
		if (properties && !failed) {
			VkPhysicalDeviceProperties p; properties(layer->physical, &p); tick_ns = p.limits.timestampPeriod;
			VkQueryPoolCreateInfo q{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO }; q.queryType = VK_QUERY_TYPE_TIMESTAMP; q.queryCount = kTimed * 4;
			if (CreateQueryPool(layer->device, &q, nullptr, &queries) != VK_SUCCESS) queries = VK_NULL_HANDLE;
		}
		if (!failed) create_pipelines();
	}
	VkDescriptorSetLayout set_layout(std::initializer_list<VkDescriptorType> types, VkShaderStageFlags stage) {
		std::vector<VkDescriptorSetLayoutBinding> list;
		for (auto type : types) list.push_back({ uint32_t(list.size()), type, 1, stage, nullptr });
		VkDescriptorSetLayoutCreateInfo info{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
		info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; info.bindingCount = uint32_t(list.size()); info.pBindings = list.data();
		VkDescriptorSetLayout out{}; check(CreateDescriptorSetLayout(layer->device, &info, nullptr, &out), "descriptor layout"); return out;
	}
	VkPipelineLayout pipeline_layout(VkDescriptorSetLayout set, VkShaderStageFlags stage, uint32_t size) {
		const VkPushConstantRange range{ stage, 0, size };
		VkPipelineLayoutCreateInfo info{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
		info.setLayoutCount = 1; info.pSetLayouts = &set; info.pushConstantRangeCount = 1; info.pPushConstantRanges = &range;
		VkPipelineLayout out{}; check(CreatePipelineLayout(layer->device, &info, nullptr, &out), "pipeline layout"); return out;
	}
	VkShaderModule module(const uint32_t *code, size_t size) {
		VkShaderModuleCreateInfo info{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO }; info.codeSize = size; info.pCode = code;
		VkShaderModule out{}; check(CreateShaderModule(layer->device, &info, nullptr, &out), "shader"); return out;
	}
	static constexpr uint32_t kPushSize = sizeof(float) * (4 * 10 + 6);
	void create_pipelines() {
		VkSamplerCreateInfo si{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
		si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		check(CreateSampler(layer->device, &si, nullptr, &sampler), "sampler");
		constexpr auto image = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, storage = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		inputs_set = set_layout({ image, image, image, storage, storage, storage }, VK_SHADER_STAGE_COMPUTE_BIT);
		result_set = set_layout({ image }, VK_SHADER_STAGE_FRAGMENT_BIT);
		inputs_layout = pipeline_layout(inputs_set, VK_SHADER_STAGE_COMPUTE_BIT, kPushSize);
		result_layout = pipeline_layout(result_set, VK_SHADER_STAGE_FRAGMENT_BIT, sizeof(float));
		if (failed) return;
		small_set = set_layout({ image, storage }, VK_SHADER_STAGE_COMPUTE_BIT);
		small_layout = pipeline_layout(small_set, VK_SHADER_STAGE_COMPUTE_BIT, sizeof(float) * 6);
		if (failed) return;
		const auto compute = [&](const uint32_t *code, size_t size, VkPipelineLayout layout) {
			VkPipeline out{}; const auto shader = module(code, size);
			VkComputePipelineCreateInfo info{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
			info.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, shader, "main" }; info.layout = layout;
			if (shader) check(CreateComputePipelines(layer->device, VK_NULL_HANDLE, 1, &info, nullptr, &out), "compute pipeline");
			DestroyShaderModule(layer->device, shader, nullptr); return out;
		};
		inputs_pipeline = compute(kInputsCompute, sizeof(kInputsCompute), inputs_layout);
		stretch_pipeline = compute(kStretchCompute, sizeof(kStretchCompute), small_layout);
		ao_depth_pipeline = compute(kAoDepthCompute, sizeof(kAoDepthCompute), small_layout);
		down_pipeline = compute(kDownCompute, sizeof(kDownCompute), small_layout);
	}
	// The pass keeps the image a colour attachment, the state in which the game's own pass leaves it.
	bool create_result(VkFormat format) {
		if (result_pipeline && pass_format == format) return true;
		if (result_pipeline) { log("Vulkan DLSS: resolved format changed"); failed = true; return false; }
		VkAttachmentDescription attachment{ 0, format, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
			VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
		const VkAttachmentReference reference{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
		VkSubpassDescription subpass{}; subpass.colorAttachmentCount = 1; subpass.pColorAttachments = &reference;
		VkRenderPassCreateInfo rp{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO }; rp.attachmentCount = 1; rp.pAttachments = &attachment; rp.subpassCount = 1; rp.pSubpasses = &subpass;
		if (!check(CreateRenderPass(layer->device, &rp, nullptr, &pass), "render pass")) return false;
		const auto vs = module(kResultVertex, sizeof(kResultVertex)), fs = module(kResultFragment, sizeof(kResultFragment));
		if (failed) return false;
		const VkPipelineShaderStageCreateInfo stages[2] = {
			{ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main" },
			{ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main" } };
		VkPipelineVertexInputStateCreateInfo vertex{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
		VkPipelineInputAssemblyStateCreateInfo assembly{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO }; assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
		VkPipelineViewportStateCreateInfo view{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO }; view.viewportCount = view.scissorCount = 1;
		VkPipelineRasterizationStateCreateInfo raster{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO }; raster.lineWidth = 1;
		VkPipelineMultisampleStateCreateInfo samples{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO }; samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
		VkPipelineColorBlendAttachmentState target{}; target.colorWriteMask = 15;
		VkPipelineColorBlendStateCreateInfo blend{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO }; blend.attachmentCount = 1; blend.pAttachments = &target;
		// Everything the game may have set stays dynamic: a static value here would invalidate its own.
		const VkDynamicState dynamic[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
			VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE };
		VkPipelineDynamicStateCreateInfo dyn{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO }; dyn.dynamicStateCount = uint32_t(std::size(dynamic)); dyn.pDynamicStates = dynamic;
		VkGraphicsPipelineCreateInfo info{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
		info.stageCount = 2; info.pStages = stages; info.pVertexInputState = &vertex; info.pInputAssemblyState = &assembly; info.pViewportState = &view;
		info.pRasterizationState = &raster; info.pMultisampleState = &samples; info.pColorBlendState = &blend; info.pDynamicState = &dyn; info.layout = result_layout; info.renderPass = pass;
		check(CreateGraphicsPipelines(layer->device, VK_NULL_HANDLE, 1, &info, nullptr, &result_pipeline), "result pipeline");
		DestroyShaderModule(layer->device, vs, nullptr); DestroyShaderModule(layer->device, fs, nullptr);
		pass_format = format;
		return !failed;
	}
	bool create(Image &out, uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT) {
		out.format = format; out.width = w; out.height = h;
		VkImageCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO }; info.imageType = VK_IMAGE_TYPE_2D; info.format = format; info.extent = { w, h, 1 };
		info.mipLevels = info.arrayLayers = 1; info.samples = VK_SAMPLE_COUNT_1_BIT; info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | usage;
		if (!check(CreateImage(layer->device, &info, nullptr, &out.image), "image")) return false;
		VkMemoryRequirements need; GetImageMemoryRequirements(layer->device, out.image, &need);
		VkMemoryAllocateInfo alloc{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO }; alloc.allocationSize = need.size; alloc.memoryTypeIndex = ~0u;
		for (uint32_t i = 0; i < memory_types.memoryTypeCount && alloc.memoryTypeIndex == ~0u; ++i)
			if ((need.memoryTypeBits >> i & 1) && (memory_types.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) alloc.memoryTypeIndex = i;
		if (!check(AllocateMemory(layer->device, &alloc, nullptr, &out.memory), "image memory") || !check(BindImageMemory(layer->device, out.image, out.memory, 0), "image bind")) return false;
		VkImageViewCreateInfo view{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO }; view.image = out.image; view.viewType = VK_IMAGE_VIEW_TYPE_2D; view.format = format;
		view.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		return check(CreateImageView(layer->device, &view, nullptr, &out.view), "image view");
	}
	void destroy(Image &i) {
		if (i.view) DestroyImageView(layer->device, i.view, nullptr);
		if (i.image) DestroyImage(layer->device, i.image, nullptr);
		if (i.memory) FreeMemory(layer->device, i.memory, nullptr);
		i = {};
	}
	// Command buffers that are recorded or still running may use an object the add-on replaces, so it is
	// destroyed only kKeep frames later.
	static constexpr uint64_t kKeep = 8;
	struct Dead { uint64_t frame = 0; NVSDK_NGX_Handle *feature = nullptr; std::vector<Image> images; std::vector<VkFramebuffer> frames; };
	std::vector<Dead> dead;
	inline static std::mutex dead_mutex;
	uint64_t now = 0; // the present counter
	void bury(Dead d) { const std::lock_guard lock(dead_mutex); d.frame = now; dead.push_back(std::move(d)); }
	void purge() { // on the thread that evaluates: NGX is not called from two at once
		const std::lock_guard lock(dead_mutex);
		std::erase_if(dead, [&](Dead &d) {
			if (d.frame + kKeep > now) return false;
			if (d.feature) NVSDK_NGX_VULKAN_ReleaseFeature(d.feature);
			for (auto &i : d.images) destroy(i);
			for (auto f : d.frames) DestroyFramebuffer(layer->device, f, nullptr);
			return true;
		});
	}
	void release_feature() {
		if (!feature && !color.image) return;
		Dead d; d.feature = feature; feature = nullptr;
		for (Image *i : { &color, &depth, &motion, &output, &full, &across, &fitted }) { d.images.push_back(*i); *i = {}; }
		{ const std::lock_guard lock(frames_mutex); for (auto &f : frames) d.frames.push_back(f.handle); frames.clear(); }
		width = height = out_width = out_height = 0;
		bury(std::move(d));
	}
	// The game may already be recording the next frame with objects of ours on another thread, so apart from
	// NGX nothing is destroyed here: this happens at exit and when a developer swaps the core.
	void stop() {
		if (layer && DeviceWaitIdle) {
			DeviceWaitIdle(layer->device);
			if (feature) NVSDK_NGX_VULKAN_ReleaseFeature(feature);
			for (auto &d : dead) if (d.feature) NVSDK_NGX_VULKAN_ReleaseFeature(d.feature);
		}
		if (parameters) NVSDK_NGX_VULKAN_DestroyParameters(parameters);
		if (started) NVSDK_NGX_VULKAN_Shutdown1(layer->device);
		*this = {};
	}
	// With a capture: what DLSS got and gave, for that frame and the next, as raw files.
	struct Dump { uint64_t frame; VkBuffer buffer{}; VkDeviceMemory memory{}; const uint8_t *data = nullptr; struct Part { std::string name; VkDeviceSize offset, size; }; std::vector<Part> parts; };
	std::vector<Dump> dumps;
	inline static std::mutex dumps_mutex;
	inline static std::atomic<int> dump_left = 0;
	void dump(VkCommandBuffer cmd, const Resolve &in, uint64_t frame) {
		std::vector<std::pair<const char *, Image *>> images = { { "color", &color }, { "depth", &depth }, { "motion", &motion }, { "output", &output } };
		if (fitted.view) images.push_back({ "fitted", &fitted }); // the output scaled down to the screen
		Dump d{ frame }; VkDeviceSize total = 0;
		for (const auto &[name, i] : images) {
			const uint32_t w = i->width, h = i->height;
			const VkDeviceSize size = VkDeviceSize(w) * h * (i->format == VK_FORMAT_R32_SFLOAT ? 4 : 8);
			d.parts.push_back({ std::to_string(frame) + "_" + name + "_" + std::to_string(w) + "x" + std::to_string(h), total, size }); total += size;
		}
		VkBufferCreateInfo info{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO }; info.size = total; info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		if (CreateBuffer(layer->device, &info, nullptr, &d.buffer) != VK_SUCCESS) return;
		VkMemoryRequirements need; GetBufferMemoryRequirements(layer->device, d.buffer, &need);
		VkMemoryAllocateInfo alloc{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO }; alloc.allocationSize = need.size; alloc.memoryTypeIndex = ~0u;
		constexpr VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
		for (uint32_t i = 0; i < memory_types.memoryTypeCount && alloc.memoryTypeIndex == ~0u; ++i)
			if ((need.memoryTypeBits >> i & 1) && (memory_types.memoryTypes[i].propertyFlags & want) == want) alloc.memoryTypeIndex = i;
		void *data = nullptr;
		if (AllocateMemory(layer->device, &alloc, nullptr, &d.memory) != VK_SUCCESS || BindBufferMemory(layer->device, d.buffer, d.memory, 0) != VK_SUCCESS ||
			MapMemory(layer->device, d.memory, 0, VK_WHOLE_SIZE, 0, &data) != VK_SUCCESS) { DestroyBuffer(layer->device, d.buffer, nullptr); if (d.memory) FreeMemory(layer->device, d.memory, nullptr); return; }
		d.data = static_cast<const uint8_t *>(data);
		memory_barrier(cmd);
		for (size_t k = 0; k < std::size(images); ++k) {
			const Image &i = *images[k].second;
			barrier(cmd, i.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
			VkBufferImageCopy c{}; c.bufferOffset = d.parts[k].offset; c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; c.imageExtent = { i.width, i.height, 1 };
			CmdCopyImageToBuffer(cmd, i.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, d.buffer, 1, &c);
			barrier(cmd, i.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		}
		log("picture dump: frame %llu jitter %.5f %.5f", (unsigned long long)frame, in.jitter[0], in.jitter[1]);
		const std::lock_guard lock(dumps_mutex); dumps.push_back(std::move(d));
	}
	void write_dumps(const std::wstring &dir, uint64_t frame) { // at present, once the GPU is done with them
		const std::lock_guard lock(dumps_mutex);
		std::erase_if(dumps, [&](const Dump &d) {
			if (d.frame + 10 > frame) return false;
			CreateDirectoryW(dir.c_str(), nullptr);
			for (const auto &p : d.parts) if (FILE *f = _wfopen((dir + L"\\img_" + std::wstring(p.name.begin(), p.name.end()) + L".raw").c_str(), L"wb")) { fwrite(d.data + p.offset, 1, size_t(p.size), f); fclose(f); }
			DestroyBuffer(layer->device, d.buffer, nullptr); FreeMemory(layer->device, d.memory, nullptr);
			return true;
		});
	}
	void forget(VkImageView view) { // the game destroys a view that a framebuffer of ours names
		const std::lock_guard lock(frames_mutex);
		for (auto &f : frames) if (f.view == view) f.view = VK_NULL_HANDLE;
	}
	void barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to) {
		VkImageMemoryBarrier b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
		b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT; b.oldLayout = from; b.newLayout = to;
		b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = image; b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
	}
	void memory_barrier(VkCommandBuffer cmd) {
		VkMemoryBarrier b{ VK_STRUCTURE_TYPE_MEMORY_BARRIER }; b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
		CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
	}
	VkFramebuffer framebuffer(VkImageView view, uint32_t w, uint32_t h) {
		const std::lock_guard lock(frames_mutex);
		for (const auto &f : frames) if (f.view == view && f.width == w && f.height == h) return f.handle;
		VkFramebufferCreateInfo info{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO }; info.renderPass = pass; info.attachmentCount = 1; info.pAttachments = &view;
		info.width = w; info.height = h; info.layers = 1;
		VkFramebuffer out{};
		if (check(CreateFramebuffer(layer->device, &info, nullptr, &out), "framebuffer")) frames.push_back({ view, out, w, h });
		return out;
	}
	// Outside a render pass, right after the game's resolve.
	// Reads one image into one of ours. Outside a render pass; leaves the compute state changed.
	void small_pass(VkCommandBuffer cmd, VkPipeline pipeline, VkImageView from, VkImageLayout layout, Image &to, const float push[6], uint32_t w, uint32_t h) {
		memory_barrier(cmd);
		barrier(cmd, to.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
		const VkDescriptorImageInfo images[2] = { { sampler, from, layout }, { VK_NULL_HANDLE, to.view, VK_IMAGE_LAYOUT_GENERAL } };
		VkWriteDescriptorSet writes[2]{};
		for (uint32_t i = 0; i < 2; ++i) {
			writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; writes[i].dstBinding = i; writes[i].descriptorCount = 1; writes[i].pImageInfo = &images[i];
			writes[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		}
		CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
		CmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, small_layout, 0, 2, writes);
		CmdPushConstants(cmd, small_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(float) * 6, push);
		CmdDispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
		barrier(cmd, to.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	}
	bool run(VkCommandBuffer cmd, const Resolve &in, uint64_t frame, float sharpness) {
		purge();
		if (!available || failed || !inputs_pipeline || !create_result(in.dest_format)) return false;
		const float super = max(1.0f, min(supersample, 3.0f * in.width / in.out_width)); // DLSS enlarges three times at most
		const uint32_t sw = uint32_t(in.out_width * super + 0.5f), sh = uint32_t(in.out_height * super + 0.5f);
		const unsigned wanted = model; // the overlay may change it meanwhile
		const bool fresh = !feature || created_model != wanted || super_width != sw || super_height != sh || width != in.width || height != in.height || out_width != in.out_width || out_height != in.out_height;
		const bool scaled = in.width != in.out_width || in.height != in.out_height;
		if (fresh) {
			release_feature();
			if (!create(color, in.width, in.height, VK_FORMAT_R16G16B16A16_SFLOAT) || !create(depth, in.width, in.height, VK_FORMAT_R32_SFLOAT) ||
				!create(motion, in.width, in.height, VK_FORMAT_R16G16B16A16_SFLOAT) || !create(output, sw, sh, VK_FORMAT_R16G16B16A16_SFLOAT)) return false;
			if ((sw != in.out_width || sh != in.out_height) && (!create(across, in.out_width, sh, VK_FORMAT_R16G16B16A16_SFLOAT) || !create(fitted, in.out_width, in.out_height, VK_FORMAT_R16G16B16A16_SFLOAT))) return false;
			if (scaled && !create(full, in.out_width, in.out_height, in.dest_format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) return false;
			width = in.width; height = in.height; out_width = in.out_width; out_height = in.out_height; super_width = sw; super_height = sh;
			NVSDK_NGX_DLSS_Create_Params params{};
			params.Feature.InWidth = width; params.Feature.InHeight = height; params.Feature.InTargetWidth = sw; params.Feature.InTargetHeight = sh;
			const float ratio = float(width) / float(sw);
			params.Feature.InPerfQualityValue = ratio > 0.99f ? NVSDK_NGX_PerfQuality_Value_DLAA : ratio > 0.62f ? NVSDK_NGX_PerfQuality_Value_MaxQuality :
				ratio > 0.54f ? NVSDK_NGX_PerfQuality_Value_Balanced : ratio > 0.42f ? NVSDK_NGX_PerfQuality_Value_MaxPerf : NVSDK_NGX_PerfQuality_Value_UltraPerformance;
			params.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
			for (const char *key : { NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced,
					NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance }) parameters->Set(key, wanted);
			const auto created = NGX_VULKAN_CREATE_DLSS_EXT(cmd, 1, 1, &feature, parameters, &params);
			log("Vulkan DLSS create %ux%u -> %ux%u model %u result=0x%08x", width, height, sw, sh, wanted, created);
			created_model = wanted;
			if (NVSDK_NGX_FAILED(created)) { failed = true; return false; }
		}
		const auto target = framebuffer(scaled ? full.view : in.dest, out_width, out_height);
		if (!target) return false;

		stamp(cmd, 0);
		memory_barrier(cmd);
		for (Image *i : { &color, &depth, &motion, &output }) barrier(cmd, i->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
		const VkDescriptorImageInfo images[6] = {
			{ sampler, in.color, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL }, { sampler, in.depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL }, { sampler, in.velocity, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
			{ VK_NULL_HANDLE, color.view, VK_IMAGE_LAYOUT_GENERAL }, { VK_NULL_HANDLE, depth.view, VK_IMAGE_LAYOUT_GENERAL }, { VK_NULL_HANDLE, motion.view, VK_IMAGE_LAYOUT_GENERAL } };
		VkWriteDescriptorSet writes[6]{};
		for (uint32_t i = 0; i < 6; ++i) {
			writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; writes[i].dstBinding = i; writes[i].descriptorCount = 1; writes[i].pImageInfo = &images[i];
			writes[i].descriptorType = i < 3 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		}
		float push[kPushSize / sizeof(float)];
		memcpy(push, in.prev, sizeof(in.prev)); memcpy(push + 12, in.low, sizeof(in.low));
		push[40] = in.jitter[0]; push[41] = in.jitter[1]; push[42] = float(width); push[43] = float(height); push[44] = float(out_width); push[45] = float(out_height);
		CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, inputs_pipeline);
		CmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, inputs_layout, 0, 6, writes);
		CmdPushConstants(cmd, inputs_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, kPushSize, push);
		CmdDispatch(cmd, (width + 7) / 8, (height + 7) / 8, 1);
		for (Image *i : { &color, &depth, &motion }) barrier(cmd, i->image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

		stamp(cmd, 1);

		const VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		const auto resource = [&](const Image &i, bool write) { return NVSDK_NGX_Create_ImageView_Resource_VK(i.view, i.image, range, i.format, i.width, i.height, write); };
		auto r_color = resource(color, false), r_depth = resource(depth, false), r_motion = resource(motion, false), r_output = resource(output, true);
		NVSDK_NGX_VK_DLSS_Eval_Params params{};
		params.Feature.pInColor = &r_color; params.Feature.pInOutput = &r_output; params.pInDepth = &r_depth; params.pInMotionVectors = &r_motion;
		params.InRenderSubrectDimensions = { width, height }; params.InMVScaleX = params.InMVScaleY = 1;
		params.InJitterOffsetX = in.jitter[0]; params.InJitterOffsetY = in.jitter[1]; // The game records on other threads, so the frame counter may stand still or skip one between two
		// evaluations that follow each other. Only a real gap ends the history.
		uneven += !fresh && last_eval + 1 != frame;
		params.InReset = fresh || frame > last_eval + 4; resets += params.InReset;
		const auto evaluated = NGX_VULKAN_EVALUATE_DLSS_EXT(cmd, feature, parameters, &params);
		if (NVSDK_NGX_FAILED(evaluated)) { log("Vulkan DLSS evaluate failed=0x%08x", evaluated); failed = true; return false; }
		if (fresh) log("Vulkan DLSS evaluate ok, jitter=(%g,%g)", in.jitter[0], in.jitter[1]);
		stamp(cmd, 2);
		last_eval = frame;

		barrier(cmd, output.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		if (fitted.view) {
			const float horizontal[6] = { 1, 0 }, vertical[6] = { 0, 1 };
			small_pass(cmd, down_pipeline, output.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, across, horizontal, out_width, super_height);
			small_pass(cmd, down_pipeline, across.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, fitted, vertical, out_width, out_height);
		}
		VkRenderPassBeginInfo begin{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO }; begin.renderPass = pass; begin.framebuffer = target; begin.renderArea.extent = { out_width, out_height };
		const VkViewport view{ 0, 0, float(out_width), float(out_height), 0, 1 }; const VkRect2D area{ {}, { out_width, out_height } };
		if (scaled) barrier(cmd, full.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
		const VkDescriptorImageInfo picture{ sampler, fitted.view ? fitted.view : output.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
		VkWriteDescriptorSet write = writes[0]; write.pImageInfo = &picture;
		CmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
		CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, result_pipeline);
		CmdSetViewport(cmd, 0, 1, &view); CmdSetScissor(cmd, 0, 1, &area);
		CmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, result_layout, 0, 1, &write);
		CmdPushConstants(cmd, result_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(sharpness), &sharpness);
		CmdDraw(cmd, 3, 1, 0, 0);
		CmdEndRenderPass(cmd);
		if (scaled) barrier(cmd, full.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		memory_barrier(cmd);
		stamp(cmd, 3);
#ifndef D16_RELEASE
		if (dump_left > 0) { --dump_left; dump(cmd, in, frame); }
#endif
#ifdef D16_RELEASE
		constexpr uint64_t every = ~0ull; // once
#else
		constexpr uint64_t every = 1000;
#endif
		if (++evaluations % every == 200) log("Vulkan DLSS: %llu evaluations, %llu resets, %llu uneven; GPU ms inputs %.2f, DLSS %.2f, output %.2f", (unsigned long long)evaluations, (unsigned long long)resets, (unsigned long long)uneven, ms[0], ms[1], ms[2]);
		return true;
	}
};
}
