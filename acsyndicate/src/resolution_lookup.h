// Read-only calibration for renderer settings in an unfamiliar executable.
// No code signatures, instruction changes, or speculative writes.
#pragma once
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <vector>

namespace acs_resolution {
// Confirmed renderer settings, not the graphics-menu copy. Unknown layouts
// still require read-only calibration; never infer an RVA from a nearby build.
inline uintptr_t known_offset(uint32_t timestamp, size_t image_size)
{
	if (timestamp == 0x57b2e43b && image_size >= 0x716283c + 32)
		return 0x716283c;
	if (timestamp == 0x6932e389 && image_size == 0xa422000)
		return 0x716bf8c;
	return 0;
}

struct Settings {
	uint32_t words[16];
	int width() const { return static_cast<int>(words[8]); }
	int height() const { return static_cast<int>(words[9]); }
};

inline bool plausible(const Settings &s, uint32_t vendor, uint32_t device)
{
	if (vendor == 0 || device == 0 || s.words[0] != vendor || s.words[1] != device ||
		s.width() < 640 || s.width() > 7680 || s.height() < 360 || s.height() > 4320 || s.words[10] > 1000)
		return false;
	for (unsigned i = 11; i < 16; ++i)
		if (s.words[i] > 5) return false;
	return true;
}

inline bool writable(const void *address, size_t bytes)
{
	MEMORY_BASIC_INFORMATION info = {};
	if (!address || !bytes || !VirtualQuery(address, &info, sizeof(info)) || info.State != MEM_COMMIT ||
		(info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0 ||
		((info.Protect & 0xff) != PAGE_READWRITE && (info.Protect & 0xff) != PAGE_WRITECOPY))
		return false;
	const auto start = reinterpret_cast<uintptr_t>(address);
	const auto region = reinterpret_cast<uintptr_t>(info.BaseAddress);
	return start >= region && start - region <= info.RegionSize && bytes <= info.RegionSize - (start - region);
}

inline bool read(int *dimensions, Settings &result)
{
	const auto start = reinterpret_cast<uintptr_t>(dimensions);
	if (start < 32 || !writable(reinterpret_cast<const void *>(start - 32), sizeof(result))) return false;
	std::memcpy(&result, reinterpret_cast<const void *>(start - 32), sizeof(result));
	return true;
}

struct Candidate {
	int *dimensions = nullptr;
	int seed_width = 0, seed_height = 0, previous_width = 0, previous_height = 0;
	unsigned changed_samples = 0;
};

// Matching a single static size cannot distinguish render settings from a
// display/profile copy. Require the candidate to follow a real size change,
// matching actual FXAA dimensions on two distinct subsequent observations.
inline bool observe(Candidate &candidate, const Settings &settings, int width, int height)
{
	if (settings.width() != width || settings.height() != height) {
		candidate.changed_samples = 0;
		return false;
	}
	if (!candidate.seed_width) {
		candidate.seed_width = width; candidate.seed_height = height;
	}
	const bool changed = width != candidate.seed_width || height != candidate.seed_height;
	const bool repeated = width == candidate.previous_width && height == candidate.previous_height;
	candidate.changed_samples = changed ? (repeated ? candidate.changed_samples + (candidate.changed_samples < 2) : 1) : 0;
	candidate.previous_width = width; candidate.previous_height = height;
	return candidate.changed_samples >= 2;
}

struct Lookup {
	std::vector<Candidate> candidates;
	uint64_t next_scan = 0, next_observation = 0, last_frame = ~0ull;
	bool overflow = false;

	// Search only writable, non-executable sections of the main image. Scan once
	// when candidates exist; later observations touch only those small blocks.
	bool scan(const uint8_t *base, size_t size, uint32_t vendor, uint32_t device)
	{
		candidates.clear(); overflow = false;
		if (!base || size < sizeof(IMAGE_NT_HEADERS64)) return false;
		const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
		if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 ||
			static_cast<size_t>(dos->e_lfanew) > size - sizeof(IMAGE_NT_HEADERS64)) return false;
		const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(base + dos->e_lfanew);
		if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
			nt->FileHeader.NumberOfSections > 96) return false;
		const auto *sections = IMAGE_FIRST_SECTION(nt);
		const size_t table = reinterpret_cast<const uint8_t *>(sections) - base;
		if (table > size || nt->FileHeader.NumberOfSections > (size - table) / sizeof(*sections)) return false;
		for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
			const auto &section = sections[i];
			if (!(section.Characteristics & IMAGE_SCN_MEM_WRITE) || (section.Characteristics & IMAGE_SCN_MEM_EXECUTE) ||
				section.VirtualAddress >= size || section.Misc.VirtualSize > size - section.VirtualAddress) continue;
			uintptr_t cursor = reinterpret_cast<uintptr_t>(base + section.VirtualAddress);
			const uintptr_t end = cursor + section.Misc.VirtualSize;
			while (cursor < end) {
				MEMORY_BASIC_INFORMATION info = {};
				if (!VirtualQuery(reinterpret_cast<const void *>(cursor), &info, sizeof(info))) break;
				uintptr_t stop = reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize;
				if (stop > end) stop = end;
				if (stop <= cursor) break;
				if (writable(reinterpret_cast<const void *>(cursor), stop - cursor)) {
					uintptr_t p = (cursor + 3) & ~uintptr_t(3);
					while (p < stop && stop - p >= sizeof(Settings)) {
						// The fixed GPU vendor/device anchor is independent of an RVA.
						const auto *words = reinterpret_cast<const uint32_t *>(p);
						if (words[0] == vendor && words[1] == device) {
							Settings settings; std::memcpy(&settings, words, sizeof(settings));
							if (plausible(settings, vendor, device)) {
								int *dimensions = reinterpret_cast<int *>(p + 32);
								bool duplicate = false;
								for (const auto &candidate : candidates) duplicate |= candidate.dimensions == dimensions;
								if (!duplicate) {
									if (candidates.size() == 64) { candidates.clear(); overflow = true; return false; }
									candidates.push_back({ dimensions });
								}
							}
						}
						p += 4;
					}
				}
				cursor = stop;
			}
		}
		return !candidates.empty();
	}

	int *observe_all(uint32_t vendor, uint32_t device, int width, int height)
	{
		int *found = nullptr;
		unsigned matches = 0;
		for (auto &candidate : candidates) {
			Settings settings;
			if (!read(candidate.dimensions, settings) || !plausible(settings, vendor, device)) {
				candidate = { candidate.dimensions };
				continue;
			}
			if (observe(candidate, settings, width, height)) { found = candidate.dimensions; ++matches; }
		}
		return matches == 1 ? found : nullptr;
	}
};
}
