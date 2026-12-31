#pragma once
// Draws of the game with single images or constants exchanged. The game's descriptor set is copied into one
// of ours, so nothing the game owns is changed. Recording happens on several threads at once.
#include "vk_dlss.h"
#include <memory>
#include <unordered_map>

namespace d16::vk {
// What a command list has bound for graphics or compute, set 0 only (the game uses no other).
struct Bound {
	VkPipelineLayout layout{};
	uint64_t table = 0;
	uint32_t offsets[8] = {}, offset_count = 0;
	bool replaced = false; // one of our sets is bound instead
};
struct Change {
	uint32_t binding;
	VkImageView view{}; VkSampler sampler{}; // an image
	uint32_t offset = 0, size = 0;           // or constants, at this place in the slot's buffer
};
struct Replace {
	static constexpr uint32_t kSlots = 8, kBytes = 4 << 20;
	struct Slot {
		std::mutex mutex;
		VkDescriptorPool pool{};
		VkBuffer buffer{};
		uint8_t *data = nullptr;
		std::atomic<uint32_t> used = 0;
		std::unordered_map<uint64_t, VkDescriptorSet> sets;      // textured draws: by the game's set
		std::unordered_map<uint64_t, uint32_t> constants;        // and by the address of their constants
	};
	std::unique_ptr<Slot[]> slots; // by frame; a slot is used again after kSlots frames
	bool ready = false, failed = false;

	void start(Dlss &d) {
		if (ready || failed || !d.available || d.failed) return;
		failed = true; slots = std::make_unique<Slot[]>(kSlots);
		const auto dev = d.layer->device;
		for (uint32_t s = 0; s < kSlots; ++s) {
			Slot &slot = slots[s];
			std::vector<VkDescriptorPoolSize> sizes;
			for (uint32_t type = 0; type <= VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT; ++type) sizes.push_back({ VkDescriptorType(type), type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ? 8192u : 2048u });
			VkDescriptorPoolCreateInfo pool{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO }; pool.maxSets = 512; pool.poolSizeCount = uint32_t(sizes.size()); pool.pPoolSizes = sizes.data();
			if (!d.check(d.CreateDescriptorPool(dev, &pool, nullptr, &slot.pool), "descriptor pool")) return;
			VkBufferCreateInfo info{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO }; info.size = kBytes; info.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
			if (!d.check(d.CreateBuffer(dev, &info, nullptr, &slot.buffer), "constant buffer")) return;
			VkMemoryRequirements need; d.GetBufferMemoryRequirements(dev, slot.buffer, &need);
			VkMemoryAllocateInfo alloc{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO }; alloc.allocationSize = need.size; alloc.memoryTypeIndex = ~0u;
			constexpr VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
			for (uint32_t i = 0; i < d.memory_types.memoryTypeCount && alloc.memoryTypeIndex == ~0u; ++i)
				if ((need.memoryTypeBits >> i & 1) && (d.memory_types.memoryTypes[i].propertyFlags & want) == want) alloc.memoryTypeIndex = i;
			VkDeviceMemory memory{}; void *data = nullptr;
			if (!d.check(d.AllocateMemory(dev, &alloc, nullptr, &memory), "constant memory") || !d.check(d.BindBufferMemory(dev, slot.buffer, memory, 0), "constant bind") ||
				!d.check(d.MapMemory(dev, memory, 0, VK_WHOLE_SIZE, 0, &data), "constant map")) return;
			slot.data = static_cast<uint8_t *>(data);
		}
		ready = true; failed = false;
	}
	void begin_frame(Dlss &d, unsigned frame) {
		if (!ready) return;
		Slot &slot = slots[frame % kSlots]; const std::lock_guard lock(slot.mutex);
		d.ResetDescriptorPool(d.layer->device, slot.pool, 0); slot.sets.clear(); slot.constants.clear(); slot.used = 0;
	}
	// A copy of constants in the slot's buffer; `data` is where to change it. Null when the slot is full.
	uint8_t *constants(unsigned frame, const uint8_t *from, uint32_t size, uint32_t &offset) {
		Slot &slot = slots[frame % kSlots];
		offset = slot.used.fetch_add((size + 255) & ~255u);
		if (offset + size > kBytes) return nullptr;
		memcpy(slot.data + offset, from, size); return slot.data + offset;
	}
	// A copy of the game's set with the changes in it. The caller holds slot.mutex.
	VkDescriptorSet copy(Dlss &d, Slot &slot, const Bound &b, const Change *changes, size_t count) {
		const auto layout = d.layer->set_layout(b.layout, 0); const auto *bindings = layout ? d.layer->set_bindings(layout) : nullptr;
		if (!bindings) return VK_NULL_HANDLE;
		VkDescriptorSetAllocateInfo alloc{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO }; alloc.descriptorPool = slot.pool; alloc.descriptorSetCount = 1; alloc.pSetLayouts = &layout;
		VkDescriptorSet set{};
		if (d.AllocateDescriptorSets(d.layer->device, &alloc, &set) != VK_SUCCESS) return VK_NULL_HANDLE;
		std::vector<VkCopyDescriptorSet> copies; std::vector<VkWriteDescriptorSet> writes;
		std::vector<VkDescriptorImageInfo> images(count); std::vector<VkDescriptorBufferInfo> buffers(count);
		for (const auto &binding : *bindings) {
			const Change *change = nullptr; size_t k = 0;
			for (; k < count; ++k) if (changes[k].binding == binding.binding) { change = &changes[k]; break; }
			if (!change) {
				if (!binding.descriptorCount) continue;
				VkCopyDescriptorSet c{ VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET }; c.srcSet = (VkDescriptorSet)b.table; c.dstSet = set; c.srcBinding = c.dstBinding = binding.binding; c.descriptorCount = binding.descriptorCount;
				copies.push_back(c); continue;
			}
			VkWriteDescriptorSet w{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET }; w.dstSet = set; w.dstBinding = binding.binding; w.descriptorCount = 1; w.descriptorType = binding.descriptorType;
			if (change->view) { images[k] = { change->sampler, change->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL }; w.pImageInfo = &images[k]; }
			else { buffers[k] = { slot.buffer, 0, change->size }; w.pBufferInfo = &buffers[k]; }
			writes.push_back(w);
		}
		d.UpdateDescriptorSets(d.layer->device, uint32_t(writes.size()), writes.data(), uint32_t(copies.size()), copies.data());
		return set;
	}
	// Dynamic offsets are in binding order: which one belongs to `binding`, or -1.
	static int dynamic_index(Dlss &d, const Bound &b, uint32_t binding) {
		const auto layout = d.layer->set_layout(b.layout, 0); const auto *bindings = layout ? d.layer->set_bindings(layout) : nullptr;
		if (!bindings) return -1;
		int before = 0; bool found = false;
		for (const auto &x : *bindings) {
			if (x.descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC && x.descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) continue;
			if (x.binding == binding) found = true; else if (x.binding < binding) before += int(x.descriptorCount);
		}
		return found && uint32_t(before) < b.offset_count ? before : -1;
	}
	void bind(Dlss &d, VkCommandBuffer cmd, bool compute, Bound &b, VkDescriptorSet set, const Change *changes, size_t count) {
		uint32_t offsets[8]; memcpy(offsets, b.offsets, sizeof(offsets));
		for (size_t k = 0; k < count; ++k) if (!changes[k].view) if (const int i = dynamic_index(d, b, changes[k].binding); i >= 0) offsets[i] = changes[k].offset;
		d.CmdBindDescriptorSets(cmd, compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS, b.layout, 0, 1, &set, b.offset_count, offsets);
		b.replaced = true;
	}
	bool apply(Dlss &d, VkCommandBuffer cmd, unsigned frame, bool compute, Bound &b, const Change *changes, size_t count) {
		Slot &slot = slots[frame % kSlots]; VkDescriptorSet set;
		{ const std::lock_guard lock(slot.mutex); set = copy(d, slot, b, changes, count); }
		if (!set) return false;
		bind(d, cmd, compute, b, set, changes, count); return true;
	}
	static void give_back(Dlss &d, VkCommandBuffer cmd, bool compute, Bound &b) {
		if (!b.table || !b.layout) return;
		const auto set = (VkDescriptorSet)b.table;
		d.CmdBindDescriptorSets(cmd, compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS, b.layout, 0, 1, &set, b.offset_count, b.offsets);
		b.replaced = false;
	}
};
// Where a shader keeps the texture width its detail level is derived from: member `vmtrfeedbackfloat`, z.
struct DetailConstant { int binding = -1; uint32_t offset = 0; };
inline DetailConstant find_detail_constant(const std::string &spirv) {
	const auto *w = reinterpret_cast<const uint32_t *>(spirv.data()); const size_t n = spirv.size() / 4;
	uint32_t type = 0, member = 0, pointer = 0, offset = 0; std::vector<uint32_t> variables; std::unordered_map<uint32_t, uint32_t> bindings;
	for (size_t i = 5; i < n && w[i] >> 16; i += w[i] >> 16) {
		const uint32_t op = w[i] & 0xffff, count = w[i] >> 16;
		if (i + count > n) break;
		if (op == 6 && count > 3 && !_stricmp(reinterpret_cast<const char *>(w + i + 3), "vmtrfeedbackfloat")) { type = w[i + 1]; member = w[i + 2]; } // OpMemberName
		if (op == 72 && count > 4 && type && w[i + 1] == type && w[i + 2] == member && w[i + 3] == 35) offset = w[i + 4]; // OpMemberDecorate Offset
		if (op == 71 && count > 3 && w[i + 2] == 33) bindings[w[i + 1]] = w[i + 3]; // OpDecorate Binding
		if (op == 32 && count > 3 && type && w[i + 3] == type) pointer = w[i + 1]; // OpTypePointer
		if (op == 59 && count > 3 && pointer && w[i + 1] == pointer) variables.push_back(w[i + 2]); // OpVariable
	}
	for (uint32_t v : variables) if (const auto b = bindings.find(v); b != bindings.end()) return { int(b->second), offset + 8 };
	return {};
}
}
