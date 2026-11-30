// Optional Windy City II asset switch. The preparation tool keeps the original
// database intact and appends a copy with only the ten headlight flags changed.
// This switches its FAT entry atomically. The engine loads it at the next launch.
#pragma once

namespace headlight_shadows {

struct State
{
	bool available = false, enabled = false;
	std::string message;
};

inline uint32_t word(const unsigned char *p)
{
	return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

inline uint32_t checksum(const unsigned char *p, size_t size)
{
	uint32_t value = 2166136261u;
	for (size_t i = 0; i < size; ++i) value = (value ^ p[i]) * 16777619u;
	return value;
}

inline bool read(const std::wstring &path, std::vector<unsigned char> &data, DWORD limit)
{
	HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) return false;
	LARGE_INTEGER size;
	bool ok = GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart <= limit;
	if (ok)
	{
		data.resize(static_cast<size_t>(size.QuadPart));
		DWORD got = 0;
		ok = ReadFile(file, data.data(), static_cast<DWORD>(data.size()), &got, nullptr) && got == data.size();
	}
	CloseHandle(file);
	return ok;
}

inline std::wstring directory(const std::wstring &bin)
{
	return bin + L"\\..\\data_win64\\mods\\tfowc2\\";
}

inline State inspect(const std::wstring &bin, std::vector<unsigned char> &manifest,
	std::vector<unsigned char> &fat)
{
	State state;
	const auto dir = directory(bin);
	if (!read(dir + L"wddlss-headlights.bin", manifest, 68)) return state;
	state.message = "Headlight shadow data is invalid. Prepare it again after restoring the mod.";
	if (manifest.size() != 68 || word(manifest.data()) != 0x31484c57 || word(manifest.data() + 4) != 1)
		return state;
	if (!read(dir + L"tfowc2.fat", fat, 4 * 1024 * 1024) || fat.size() != word(manifest.data() + 8))
		return state;
	const size_t offset = word(manifest.data() + 16);
	if (offset < 16 || offset % 16 || offset + 16 > fat.size()) return state;
	const bool original = std::memcmp(fat.data() + offset, manifest.data() + 20, 16) == 0;
	const bool enabled = std::memcmp(fat.data() + offset, manifest.data() + 36, 16) == 0;
	if (!original && !enabled) return state;
	unsigned char entry[16];
	std::memcpy(entry, fat.data() + offset, 16);
	std::memset(fat.data() + offset, 0, 16);
	const auto hash = checksum(fat.data(), fat.size());
	std::memcpy(fat.data() + offset, entry, 16);
	if (hash != word(manifest.data() + 12)) return state;
	// Also reject missing/truncated/replaced appended data after a mod update.
	HANDLE data = CreateFileW((dir + L"tfowc2.dat").c_str(), GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (data == INVALID_HANDLE_VALUE) return state;
	LARGE_INTEGER position;
	position.QuadPart = uint64_t(word(manifest.data() + 52)) | uint64_t(word(manifest.data() + 56)) << 32;
	const DWORD length = word(manifest.data() + 60);
	bool ok = length > 0 && length <= 4 * 1024 * 1024 && SetFilePointerEx(data, position, nullptr, FILE_BEGIN);
	std::vector<unsigned char> database;
	if (ok)
	{
		database.resize(length);
		DWORD got = 0;
		ok = ReadFile(data, database.data(), length, &got, nullptr) && got == length &&
			checksum(database.data(), database.size()) == word(manifest.data() + 64);
	}
	CloseHandle(data);
	if (!ok) return state;
	state.available = true;
	state.enabled = enabled;
	state.message.clear();
	return state;
}

inline State inspect(const std::wstring &bin)
{
	std::vector<unsigned char> manifest, fat;
	return inspect(bin, manifest, fat);
}

inline State set(const std::wstring &bin, bool enabled)
{
	std::vector<unsigned char> manifest, fat;
	auto state = inspect(bin, manifest, fat);
	if (!state.available || state.enabled == enabled) return state;
	std::memcpy(fat.data() + word(manifest.data() + 16), manifest.data() + (enabled ? 36 : 20), 16);
	const auto dir = directory(bin);
	const auto temporary = dir + L"tfowc2.fat.wddlss-tmp";
	HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	bool ok = false;
	if (file != INVALID_HANDLE_VALUE)
	{
		DWORD wrote = 0;
		ok = WriteFile(file, fat.data(), static_cast<DWORD>(fat.size()), &wrote, nullptr) &&
			wrote == fat.size() && FlushFileBuffers(file);
		CloseHandle(file);
		if (ok) ok = MoveFileExW(temporary.c_str(), (dir + L"tfowc2.fat").c_str(),
			MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
		if (!ok) DeleteFileW(temporary.c_str());
	}
	if (ok) return inspect(bin);
	state.message = "Could not save headlight shadows. Close ModManager and try again.";
	return state;
}

} // namespace headlight_shadows
