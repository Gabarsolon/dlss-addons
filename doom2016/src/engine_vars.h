#pragma once
// The engine's own variables, for both renderers. Only the render scale is ever written, see apply_scale.
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <unordered_map>

namespace d16::engine {
namespace {
void (*say)(const char *fmt, ...) = nullptr; // set before start_variables

// ---- Engine variables ---------------------------------------------------------------------------
// Records: +0 name, +8 default text, +0x10 description, +0x18 flags, value as int at -32 and float at -28
// (Wolfenstein has them at -8 and -4). Only the render scale is ever written, see apply_scale.
const char *const kVariables[] = {
	"r_antialiasing", "r_jitter", "r_multiSamples", "r_renderAPI", "r_sharpening", "r_TAASharpening",
	"r_TAALowPassSharpening", "r_TAAResolveFilter", "r_TAALowPassResolveFilter", "r_TAASafeMode",
	"r_TAATransparentsK", "r_TAAClearAccumulationBuffer", "r_taaNegativeLodBiasVT", "r_dofTAA", "r_dof",
	"r_motionblur", "r_motionBlurQuality", "r_hdrPostProcess", "r_swapInterval", "image_lodbias",
	"rs_enable", "rs_forceFractionX", "rs_forceFractionY", "rs_minimumResolutionScale", "rs_dropFraction", "rs_raiseFraction" };
bool section(const char *wanted, uint8_t *&begin, size_t &size)
{
	auto *base = reinterpret_cast<uint8_t *>(GetModuleHandleW(nullptr));
	const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(base + reinterpret_cast<const IMAGE_DOS_HEADER *>(base)->e_lfanew);
	const auto *header = IMAGE_FIRST_SECTION(nt);
	for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i)
		if (strncmp(reinterpret_cast<const char *>(header[i].Name), wanted, 8) == 0)
		{ begin = base + header[i].VirtualAddress; size = header[i].Misc.VirtualSize; return true; }
	return false;
}
// The engine's render scale. A record is taken only if name, default text and type are the known ones.
std::atomic<uint8_t *> g_rs_enable = nullptr, g_rs_x = nullptr, g_rs_y = nullptr;
// One pass over .rdata for all names, one over .data (250 MB here) for all pointers to them.
void list_variables()
{
	uint8_t *rdata, *data; size_t rdata_size, data_size;
	if (!section(".rdata", rdata, rdata_size) || !section(".data", data, data_size)) { say("variables: no sections"); return; }
	std::unordered_map<std::string, int> wanted;
	for (const char *name : kVariables) wanted.emplace(name, 0);
	std::unordered_map<const uint8_t *, const char *> texts;
	for (size_t i = 1; i + 40 < rdata_size; ++i)
	{
		if (rdata[i - 1] != 0 || (rdata[i] != 'r' && rdata[i] != 'i')) continue;
		const char *text = reinterpret_cast<const char *>(rdata + i);
		const size_t length = strnlen(text, 40);
		if (length < 4 || length >= 40) continue;
		if (wanted.count(std::string(text, length))) texts.emplace(rdata + i, text);
	}
	const auto readable = [&](const uint8_t *p) { return p >= rdata && p < rdata + rdata_size; };
	unsigned found = 0;
	for (size_t i = 64; i + 64 <= data_size; i += 8)
	{
		const uint8_t *pointer = *reinterpret_cast<uint8_t **>(data + i);
		if (!readable(pointer)) continue;
		const auto it = texts.find(pointer);
		if (it == texts.end()) continue;
		++found; ++wanted[it->second];
		const uint8_t *fallback = *reinterpret_cast<uint8_t **>(data + i + 8);
		const uint16_t type = *reinterpret_cast<const uint16_t *>(data + i + 0x18);
		if (readable(fallback) && !strcmp(reinterpret_cast<const char *>(fallback), "0"))
		{
			if (!strcmp(it->second, "rs_enable") && type == 0x12) g_rs_enable = data + i;
			if (!strcmp(it->second, "rs_forceFractionX") && type == 0x0c) g_rs_x = data + i;
			if (!strcmp(it->second, "rs_forceFractionY") && type == 0x0c) g_rs_y = data + i;
		}
#ifndef D16_RELEASE
		say("variable %s at .data+0x%zx default=\"%.40s\"", it->second, i, readable(fallback) ? reinterpret_cast<const char *>(fallback) : "?");
		for (int at = -48; at < 64; at += 16)
		{
			const auto *w = reinterpret_cast<const uint32_t *>(data + i + at);
			say("  %+4d: %08x %08x %08x %08x", at, w[0], w[1], w[2], w[3]);
		}
#endif
	}
	for (const auto &[name, count] : wanted) if (!count) say("variable %s: no record", name.c_str());
	say("variables: %zu names in .rdata, %u records", texts.size(), found);
}
std::thread &g_variable_thread = *new std::thread; // never destroyed: a thread not joined at exit would end the process with an error
void start_variables()
{
	if (g_variable_thread.joinable()) g_variable_thread.join();
	g_variable_thread = std::thread(list_variables);
}

// Super Resolution: the engine renders at a fraction of its size. The values that were there come back
// at full scale and when the core stops.
bool g_scale_written = false;
int g_old_enable = 0; float g_old_x = 0, g_old_y = 0;
int &value_int(uint8_t *record) { return *reinterpret_cast<int *>(record - 0x20); }
float &value_float(uint8_t *record) { return *reinterpret_cast<float *>(record - 0x1c); }
void write_scale(int enable, float x, float y)
{
	value_int(g_rs_enable) = enable; value_float(g_rs_enable) = float(enable);
	value_int(g_rs_x) = int(x); value_float(g_rs_x) = x; value_int(g_rs_y) = int(y); value_float(g_rs_y) = y;
}
void apply_scale(float scale)
{
	if (!g_rs_enable || !g_rs_x || !g_rs_y) return;
	if (scale < 0.999f)
	{
		if (!g_scale_written) { g_old_enable = value_int(g_rs_enable); g_old_x = value_float(g_rs_x); g_old_y = value_float(g_rs_y); g_scale_written = true;
			say("render scale: was enable=%d %.3f %.3f", g_old_enable, g_old_x, g_old_y); }
		write_scale(1, scale, scale);
	}
	else if (g_scale_written) { write_scale(g_old_enable, g_old_x, g_old_y); g_scale_written = false; say("render scale restored"); }
}
}
}
