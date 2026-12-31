// The Vulkan half of the add-on, for DOOMx64vk.exe. It adds the extensions DLSS needs when the game creates its
// device, and remembers handles and layouts for the core. A driver that lacks the extensions, or that refuses the
// changed request, gets the game's own request unmodified.
//
// It sits directly below ReShade, as a second layer would. ReShade loads add-ons inside its vkCreateInstance, too late
// for a layer of our own but before the game creates its device. So the entry of ReShade's exported vkCreateDevice is
// redirected here, and this puts one more link into the chain the Vulkan loader passes down. No game code is changed.
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include "vk_layer.h"
#include <vulkan/vk_layer.h>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
constexpr const char *kDeviceExtensions[] = { "VK_NVX_binary_import", "VK_NVX_image_view_handle",
	"VK_KHR_push_descriptor", "VK_KHR_buffer_device_address" };

struct Device { VkDevice handle; PFN_vkGetDeviceProcAddr next; };
std::mutex g_mutex;
VkDescriptorSetLayout set_layout(VkPipelineLayout layout, uint32_t set);
const std::vector<VkDescriptorSetLayoutBinding> *set_bindings(VkDescriptorSetLayout layout);
extern std::atomic<void (*)(VkCommandBuffer, VkRenderPassBeginInfo &, VkExtent2D)> g_begin_pass;
std::atomic<VkInstance> g_instance = VK_NULL_HANDLE; // DOOM has one
std::atomic<PFN_vkGetInstanceProcAddr> g_next_instance = nullptr;
std::vector<Device> g_devices;
d16::LayerInfo g_info{};

std::atomic<bool> g_fresh_log = true; // one file per start of the game
void log(const char *format, auto... values) {
	HMODULE self{}; GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		reinterpret_cast<const wchar_t *>(&g_info), &self);
	wchar_t path[MAX_PATH]; GetModuleFileNameW(self, path, MAX_PATH);
	std::wstring file = path; file.resize(file.find_last_of(L'\\')); file += L"\\doomdlss-layer.log";
	if (FILE *f = _wfopen(file.c_str(), g_fresh_log.exchange(false) ? L"w" : L"a")) { fprintf(f, format, values...); fputc('\n', f); fclose(f); }
}
// Only DOOM (and the offline test) is changed.
bool wanted() {
	static const bool result = [] {
		wchar_t path[MAX_PATH]; GetModuleFileNameW(nullptr, path, MAX_PATH);
		const wchar_t *name = wcsrchr(path, L'\\'); name = name ? name + 1 : path;
		return !_wcsicmp(name, L"DOOMx64vk.exe") || GetEnvironmentVariableW(L"DOOMDLSS_LAYER_TEST", nullptr, 0);
	}();
	return result;
}
PFN_vkGetDeviceProcAddr next_of(VkDevice handle) {
	const std::lock_guard lock(g_mutex);
	for (const auto &d : g_devices) if (d.handle == handle) return d.next;
	return nullptr;
}
template <class T> T *link_info(const void *chain, VkStructureType type) {
	for (auto *s = static_cast<const T *>(chain); s; s = static_cast<const T *>(s->pNext))
		if (s->sType == type && s->function == VK_LAYER_LINK_INFO) return const_cast<T *>(s);
	return nullptr;
}
bool contains(const std::vector<const char *> &list, const char *name) {
	for (const char *s : list) if (!strcmp(s, name)) return true;
	return false;
}

VKAPI_ATTR VkResult VKAPI_CALL create_device(VkPhysicalDevice physical, const VkDeviceCreateInfo *info, const VkAllocationCallbacks *alloc, VkDevice *out) {
	auto *link = link_info<VkLayerDeviceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
	if (!link) return VK_ERROR_INITIALIZATION_FAILED;
	const auto next_instance = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
	const auto next_device = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
	auto *below = link->u.pLayerInfo->pNext;
	const VkInstance instance = g_instance;
	const auto create = reinterpret_cast<PFN_vkCreateDevice>(next_instance(instance, "vkCreateDevice"));
	if (!create) return VK_ERROR_INITIALIZATION_FAILED;

	bool added = false;
	VkResult result = VK_ERROR_EXTENSION_NOT_PRESENT;
	if (wanted()) {
		std::vector<const char *> names(info->ppEnabledExtensionNames, info->ppEnabledExtensionNames + info->enabledExtensionCount);
		uint32_t count = 0;
		const auto list = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(next_instance(instance, "vkEnumerateDeviceExtensionProperties"));
		std::vector<VkExtensionProperties> have;
		if (list && list(physical, nullptr, &count, nullptr) == VK_SUCCESS) { have.resize(count); list(physical, nullptr, &count, have.data()); }
		bool supported = true;
		for (const char *name : kDeviceExtensions) {
			bool found = false;
			for (const auto &h : have) found |= !strcmp(h.extensionName, name);
			if (!found) { supported = false; log("driver lacks %s", name); }
			else if (!contains(names, name)) names.push_back(name);
		}
		if (supported) {
			auto changed = *info;
			changed.enabledExtensionCount = static_cast<uint32_t>(names.size());
			changed.ppEnabledExtensionNames = names.data();
			VkPhysicalDeviceBufferDeviceAddressFeatures address{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES };
			address.bufferDeviceAddress = VK_TRUE;
			bool present = false;
			for (auto *s = static_cast<const VkBaseInStructure *>(info->pNext); s; s = s->pNext)
				present |= s->sType == address.sType || s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
			if (!present) { address.pNext = const_cast<void *>(info->pNext); changed.pNext = &address; }
			link->u.pLayerInfo = below;
			result = create(physical, &changed, alloc, out);
			added = result == VK_SUCCESS;
			log("device with DLSS extensions: %d (game asked for %u extensions)", int(result), info->enabledExtensionCount);
			for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) log("  game: %s", info->ppEnabledExtensionNames[i]);
		}
	}
	if (result != VK_SUCCESS) { link->u.pLayerInfo = below; result = create(physical, info, alloc, out); }
	if (result == VK_SUCCESS) {
		const std::lock_guard lock(g_mutex);
		g_devices.push_back({ *out, next_device });
		g_info = { instance, physical, *out, next_instance, next_device, set_layout, set_bindings, &g_begin_pass, added };
	}
	return result;
}
VKAPI_ATTR void VKAPI_CALL destroy_device(VkDevice handle, const VkAllocationCallbacks *alloc) {
	const auto next = next_of(handle);
	if (!next) return;
	const auto destroy = reinterpret_cast<PFN_vkDestroyDevice>(next(handle, "vkDestroyDevice"));
	{
		const std::lock_guard lock(g_mutex);
		std::erase_if(g_devices, [&](const Device &d) { return d.handle == handle; });
		if (g_info.device == handle) g_info = {};
	}
	if (destroy) destroy(handle, alloc);
}

// Which buffers sit in memory the game keeps mapped, so shader constants can be read on the CPU.
struct Bound { uint64_t memory; VkDeviceSize offset; };
std::shared_mutex g_memory_mutex;
std::unordered_map<uint64_t, uint8_t *> g_mapped; // VkDeviceMemory -> address of its first byte
std::unordered_map<uint64_t, Bound> g_buffers;
template <class F> F down(VkDevice handle, const char *name) {
	const auto next = next_of(handle);
	return next ? reinterpret_cast<F>(next(handle, name)) : nullptr;
}
VKAPI_ATTR VkResult VKAPI_CALL map_memory(VkDevice handle, VkDeviceMemory memory, VkDeviceSize offset, VkDeviceSize size, VkMemoryMapFlags flags, void **data) {
	const auto result = down<PFN_vkMapMemory>(handle, "vkMapMemory")(handle, memory, offset, size, flags, data);
	if (result == VK_SUCCESS && data) { const std::lock_guard lock(g_memory_mutex); g_mapped[uint64_t(memory)] = static_cast<uint8_t *>(*data) - offset; }
	return result;
}
VKAPI_ATTR void VKAPI_CALL unmap_memory(VkDevice handle, VkDeviceMemory memory) {
	{ const std::lock_guard lock(g_memory_mutex); g_mapped.erase(uint64_t(memory)); }
	down<PFN_vkUnmapMemory>(handle, "vkUnmapMemory")(handle, memory);
}
VKAPI_ATTR void VKAPI_CALL free_memory(VkDevice handle, VkDeviceMemory memory, const VkAllocationCallbacks *alloc) {
	{ const std::lock_guard lock(g_memory_mutex); g_mapped.erase(uint64_t(memory)); }
	down<PFN_vkFreeMemory>(handle, "vkFreeMemory")(handle, memory, alloc);
}
VKAPI_ATTR VkResult VKAPI_CALL bind_buffer_memory(VkDevice handle, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset) {
	const auto result = down<PFN_vkBindBufferMemory>(handle, "vkBindBufferMemory")(handle, buffer, memory, offset);
	if (result == VK_SUCCESS) { const std::lock_guard lock(g_memory_mutex); g_buffers[uint64_t(buffer)] = { uint64_t(memory), offset }; }
	return result;
}
VKAPI_ATTR void VKAPI_CALL destroy_buffer(VkDevice handle, VkBuffer buffer, const VkAllocationCallbacks *alloc) {
	{ const std::lock_guard lock(g_memory_mutex); g_buffers.erase(uint64_t(buffer)); }
	down<PFN_vkDestroyBuffer>(handle, "vkDestroyBuffer")(handle, buffer, alloc);
}
// What the core needs to replace single descriptors of the game's sets and to widen its render passes.
std::shared_mutex g_layout_mutex;
std::unordered_map<uint64_t, std::vector<VkDescriptorSetLayout>> g_layouts;
std::unordered_map<uint64_t, VkExtent2D> g_framebuffers;
std::unordered_map<uint64_t, std::vector<VkDescriptorSetLayoutBinding>> g_bindings;
std::atomic<void (*)(VkCommandBuffer, VkRenderPassBeginInfo &, VkExtent2D)> g_begin_pass = nullptr;
std::atomic<PFN_vkCmdBeginRenderPass> g_next_begin = nullptr; // one device in this process
VkDescriptorSetLayout set_layout(VkPipelineLayout layout, uint32_t set) {
	const std::shared_lock lock(g_layout_mutex);
	const auto l = g_layouts.find(uint64_t(layout));
	return l != g_layouts.end() && set < l->second.size() ? l->second[set] : VK_NULL_HANDLE;
}
const std::vector<VkDescriptorSetLayoutBinding> *set_bindings(VkDescriptorSetLayout layout) {
	const std::shared_lock lock(g_layout_mutex);
	const auto b = g_bindings.find(uint64_t(layout));
	return b != g_bindings.end() ? &b->second : nullptr;
}
VKAPI_ATTR VkResult VKAPI_CALL create_set_layout(VkDevice handle, const VkDescriptorSetLayoutCreateInfo *info, const VkAllocationCallbacks *alloc, VkDescriptorSetLayout *out) {
	const auto result = down<PFN_vkCreateDescriptorSetLayout>(handle, "vkCreateDescriptorSetLayout")(handle, info, alloc, out);
	if (result == VK_SUCCESS) { const std::lock_guard lock(g_layout_mutex); g_bindings[uint64_t(*out)].assign(info->pBindings, info->pBindings + info->bindingCount); }
	return result;
}
VKAPI_ATTR void VKAPI_CALL destroy_set_layout(VkDevice handle, VkDescriptorSetLayout layout, const VkAllocationCallbacks *alloc) {
	{ const std::lock_guard lock(g_layout_mutex); g_bindings.erase(uint64_t(layout)); }
	down<PFN_vkDestroyDescriptorSetLayout>(handle, "vkDestroyDescriptorSetLayout")(handle, layout, alloc);
}
VKAPI_ATTR VkResult VKAPI_CALL create_pipeline_layout(VkDevice handle, const VkPipelineLayoutCreateInfo *info, const VkAllocationCallbacks *alloc, VkPipelineLayout *out) {
	const auto result = down<PFN_vkCreatePipelineLayout>(handle, "vkCreatePipelineLayout")(handle, info, alloc, out);
	if (result == VK_SUCCESS) { const std::lock_guard lock(g_layout_mutex); g_layouts[uint64_t(*out)].assign(info->pSetLayouts, info->pSetLayouts + info->setLayoutCount); }
	return result;
}
VKAPI_ATTR void VKAPI_CALL destroy_pipeline_layout(VkDevice handle, VkPipelineLayout layout, const VkAllocationCallbacks *alloc) {
	{ const std::lock_guard lock(g_layout_mutex); g_layouts.erase(uint64_t(layout)); }
	down<PFN_vkDestroyPipelineLayout>(handle, "vkDestroyPipelineLayout")(handle, layout, alloc);
}
VKAPI_ATTR VkResult VKAPI_CALL create_framebuffer(VkDevice handle, const VkFramebufferCreateInfo *info, const VkAllocationCallbacks *alloc, VkFramebuffer *out) {
	const auto result = down<PFN_vkCreateFramebuffer>(handle, "vkCreateFramebuffer")(handle, info, alloc, out);
	if (result == VK_SUCCESS) { const std::lock_guard lock(g_layout_mutex); g_framebuffers[uint64_t(*out)] = { info->width, info->height }; }
	return result;
}
VKAPI_ATTR void VKAPI_CALL destroy_framebuffer(VkDevice handle, VkFramebuffer framebuffer, const VkAllocationCallbacks *alloc) {
	{ const std::lock_guard lock(g_layout_mutex); g_framebuffers.erase(uint64_t(framebuffer)); }
	down<PFN_vkDestroyFramebuffer>(handle, "vkDestroyFramebuffer")(handle, framebuffer, alloc);
}
VKAPI_ATTR void VKAPI_CALL begin_render_pass(VkCommandBuffer cmd, const VkRenderPassBeginInfo *info, VkSubpassContents contents) {
	const auto next = g_next_begin.load();
	const auto change = g_begin_pass.load();
	if (!change) return next(cmd, info, contents);
	VkExtent2D size{};
	{ const std::shared_lock lock(g_layout_mutex); if (const auto f = g_framebuffers.find(uint64_t(info->framebuffer)); f != g_framebuffers.end()) size = f->second; }
	VkRenderPassBeginInfo copy = *info;
	if (size.width) change(cmd, copy, size);
	next(cmd, &copy, contents);
}
PFN_vkVoidFunction hooked(const char *name) {
	if (!wanted()) return nullptr;
	if (!strcmp(name, "vkCreateDescriptorSetLayout")) return reinterpret_cast<PFN_vkVoidFunction>(create_set_layout);
	if (!strcmp(name, "vkDestroyDescriptorSetLayout")) return reinterpret_cast<PFN_vkVoidFunction>(destroy_set_layout);
	if (!strcmp(name, "vkCreatePipelineLayout")) return reinterpret_cast<PFN_vkVoidFunction>(create_pipeline_layout);
	if (!strcmp(name, "vkDestroyPipelineLayout")) return reinterpret_cast<PFN_vkVoidFunction>(destroy_pipeline_layout);
	if (!strcmp(name, "vkCreateFramebuffer")) return reinterpret_cast<PFN_vkVoidFunction>(create_framebuffer);
	if (!strcmp(name, "vkDestroyFramebuffer")) return reinterpret_cast<PFN_vkVoidFunction>(destroy_framebuffer);
	if (!strcmp(name, "vkMapMemory")) return reinterpret_cast<PFN_vkVoidFunction>(map_memory);
	if (!strcmp(name, "vkUnmapMemory")) return reinterpret_cast<PFN_vkVoidFunction>(unmap_memory);
	if (!strcmp(name, "vkFreeMemory")) return reinterpret_cast<PFN_vkVoidFunction>(free_memory);
	if (!strcmp(name, "vkBindBufferMemory")) return reinterpret_cast<PFN_vkVoidFunction>(bind_buffer_memory);
	if (!strcmp(name, "vkDestroyBuffer")) return reinterpret_cast<PFN_vkVoidFunction>(destroy_buffer);
	return nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL device_proc(VkDevice handle, const char *name) {
	if (!strcmp(name, "vkGetDeviceProcAddr")) return reinterpret_cast<PFN_vkVoidFunction>(device_proc);
	if (!strcmp(name, "vkDestroyDevice")) return reinterpret_cast<PFN_vkVoidFunction>(destroy_device);
	if (const auto own = hooked(name)) return own;
	const auto next = next_of(handle);
	if (next && wanted() && !strcmp(name, "vkCmdBeginRenderPass")) {
		g_next_begin = reinterpret_cast<PFN_vkCmdBeginRenderPass>(next(handle, name));
		return g_next_begin.load() ? reinterpret_cast<PFN_vkVoidFunction>(begin_render_pass) : nullptr;
	}
	return next ? next(handle, name) : nullptr;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL instance_proc(VkInstance handle, const char *name) {
	if (!strcmp(name, "vkGetInstanceProcAddr")) return reinterpret_cast<PFN_vkVoidFunction>(instance_proc);
	if (!strcmp(name, "vkCreateDevice")) { g_instance = handle; return reinterpret_cast<PFN_vkVoidFunction>(create_device); }
	if (!strcmp(name, "vkDestroyDevice")) return reinterpret_cast<PFN_vkVoidFunction>(destroy_device);
	if (!strcmp(name, "vkGetDeviceProcAddr")) return reinterpret_cast<PFN_vkVoidFunction>(device_proc);
	if (const auto own = hooked(name)) return own;
	const auto next = g_next_instance.load();
	return next ? next(handle, name) : nullptr;
}

// --- The way in -----------------------------------------------------------------------------------
// The first bytes of ReShade's function are a jump to reshade_create_device. They are put back while ReShade's own
// code runs, so nothing has to be known about the instructions there.
using Code = std::array<uint8_t, 12>;
std::mutex g_entry_mutex;
PFN_vkCreateDevice g_entry = nullptr;
Code g_entry_code{}, g_jump{ 0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0 }; // mov rax, address; jmp rax
bool put(const Code &code) {
	void *at = reinterpret_cast<void *>(g_entry); DWORD old = 0;
	if (!VirtualProtect(at, code.size(), PAGE_EXECUTE_READWRITE, &old)) return false;
	memcpy(at, code.data(), code.size());
	VirtualProtect(at, code.size(), old, &old); FlushInstructionCache(GetCurrentProcess(), at, code.size());
	return true;
}
VKAPI_ATTR VkResult VKAPI_CALL reshade_create_device(VkPhysicalDevice physical, const VkDeviceCreateInfo *info, const VkAllocationCallbacks *alloc, VkDevice *out) {
	const std::lock_guard lock(g_entry_mutex);
	put(g_entry_code);
	auto *link = link_info<VkLayerDeviceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
	VkLayerDeviceLink own{};
	if (link && link->u.pLayerInfo) {
		own = { link->u.pLayerInfo, instance_proc, device_proc };
		g_next_instance = own.pNext->pfnNextGetInstanceProcAddr; link->u.pLayerInfo = &own;
	} else log("no layer chain: DLSS cannot be enabled");
	const auto result = g_entry(physical, info, alloc, out);
	put(g_jump);
	return result;
}
}

// From AddonInit, which ReShade calls inside vkCreateInstance.
extern "C" void d16_layer_start(HMODULE reshade) {
	if (!wanted()) return;
	// vkCreateSwapchainKHR loads "opengl32.dll" by name. Next to the game that is the ReShade copy for the OpenGL
	// version, which refuses to load beside the ReShade layer, and the swap chain then fails with -3. With the
	// system's file already loaded, that name resolves to it.
	if (!LoadLibraryExW(L"opengl32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) log("system opengl32.dll: error %lu", GetLastError());
	const std::lock_guard lock(g_entry_mutex);
	if (g_entry) return;
	g_entry = reinterpret_cast<PFN_vkCreateDevice>(GetProcAddress(reshade, "vkCreateDevice"));
	if (!g_entry) { log("this ReShade has no vkCreateDevice: DLSS cannot be enabled"); return; }
	memcpy(g_entry_code.data(), reinterpret_cast<const void *>(g_entry), g_entry_code.size());
	const auto target = &reshade_create_device; memcpy(g_jump.data() + 2, &target, sizeof(target));
	const bool ok = put(g_jump);
	log("ready below ReShade: %d", int(ok));
	if (!ok) g_entry = nullptr;
}
extern "C" void d16_layer_stop() {
	const std::lock_guard lock(g_entry_mutex);
	if (g_entry) put(g_entry_code);
	g_entry = nullptr;
}
extern "C" const uint8_t *d16_mapped(uint64_t buffer) {
	const std::shared_lock lock(g_memory_mutex);
	const auto bound = g_buffers.find(buffer);
	if (bound == g_buffers.end()) return nullptr;
	const auto memory = g_mapped.find(bound->second.memory);
	return memory == g_mapped.end() ? nullptr : memory->second + bound->second.offset;
}
extern "C" const d16::LayerInfo *d16_layer_info() {
	const std::lock_guard lock(g_mutex);
	return g_info.device ? &g_info : nullptr;
}
