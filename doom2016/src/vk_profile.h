// Development only: GPU time of every render pass and dispatch of a few frames, summed by what they draw into.
#pragma once
#include <algorithm>
#include <map>

namespace d16::vk {
#ifdef D16_RELEASE
struct Profiler {
	static constexpr bool active = false;
	template <class T> void mark(Dlss &, VkCommandBuffer, const T &) {}
	void frame(Dlss &, unsigned) {}
	void stop(Dlss &) {}
};
#else
struct Profiler {
	static constexpr uint32_t kMax = 8192; static constexpr unsigned kFrames = 8, kWait = 12;
	VkQueryPool pool{}; std::atomic<bool> active = false; std::atomic<uint32_t> next = 0;
	std::vector<std::string> labels = std::vector<std::string>(kMax); unsigned end = 0, read = 0; std::string title;
	void start(Dlss &d, unsigned frame, std::string name) {
		if (active || read || !d.layer || !d.CreateQueryPool) return;
		if (!pool) {
			VkQueryPoolCreateInfo q{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO }; q.queryType = VK_QUERY_TYPE_TIMESTAMP; q.queryCount = kMax;
			if (d.CreateQueryPool(d.layer->device, &q, nullptr, &pool) != VK_SUCCESS) { pool = VK_NULL_HANDLE; return; }
		}
		title = std::move(name); next = 0; end = frame + kFrames; read = end + kWait; active = true;
	}
	// Outside a render pass. Everything until the next mark counts for this label.
	void mark(Dlss &d, VkCommandBuffer cmd, const std::string &label) {
		if (!active) return;
		const uint32_t i = next++; if (i >= kMax) return;
		labels[i] = label; d.CmdResetQueryPool(cmd, pool, i, 1); d.CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, i);
	}
	void frame(Dlss &d, unsigned now) {
		if (active && now >= end) active = false;
		if (!read || now < read) return;
		read = 0;
		std::vector<std::pair<uint64_t, uint32_t>> times;
		for (uint32_t i = 0; i < std::min<uint32_t>(next, kMax); ++i) {
			uint64_t v[2] = {};
			if (d.GetQueryPoolResults(d.layer->device, pool, i, 1, sizeof(v), v, 16, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) == VK_SUCCESS && v[1]) times.push_back({ v[0], i });
		}
		if (times.size() < 10) return;
		std::sort(times.begin(), times.end());
		std::map<std::string, std::pair<double, unsigned>> sums; double total = 0;
		for (size_t k = 0; k + 1 < times.size(); ++k) { const double ms = double(times[k + 1].first - times[k].first) * d.tick_ns / 1e6; auto &s = sums[labels[times[k].second]]; s.first += ms; ++s.second; total += ms; }
		std::vector<std::pair<double, std::string>> list; for (const auto &s : sums) list.push_back({ s.second.first, s.first });
		std::sort(list.rbegin(), list.rend());
		log("GPU profile, %s: %.2f ms per frame, %zu marks", title.c_str(), total / kFrames, times.size());
		for (size_t k = 0; k < list.size() && k < 24; ++k) log("profile %6.3f ms  %5.1fx  %s", list[k].first / kFrames, double(sums[list[k].second].second) / kFrames, list[k].second.c_str());
	}
	void stop(Dlss &d) { active = false; read = 0; if (pool) { d.DeviceWaitIdle(d.layer->device); d.DestroyQueryPool(d.layer->device, pool, nullptr); pool = VK_NULL_HANDLE; } }
};
#endif
}
