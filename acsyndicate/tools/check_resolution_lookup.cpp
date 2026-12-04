// Exercise the real read-only lookup against synthetic image/data layouts.
#include "../src/resolution_lookup.h"
#include <cstdio>
#include <cstdlib>

using namespace acs_resolution;
unsigned checks = 0;
void check(bool good, const char *name) {
	if (!good) { std::fprintf(stderr, "FAIL: %s\n", name); std::exit(1); }
	++checks;
}
struct Image {
	uint8_t *base = static_cast<uint8_t *>(VirtualAlloc(nullptr, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
	IMAGE_NT_HEADERS64 *nt;
	Image() {
		check(base != nullptr, "allocate fixture");
		auto *dos = reinterpret_cast<IMAGE_DOS_HEADER *>(base);
		dos->e_magic = IMAGE_DOS_SIGNATURE; dos->e_lfanew = 0x100;
		nt = reinterpret_cast<IMAGE_NT_HEADERS64 *>(base + 0x100);
		nt->Signature = IMAGE_NT_SIGNATURE; nt->FileHeader.NumberOfSections = 2;
		nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
		nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
		auto *sections = IMAGE_FIRST_SECTION(nt);
		sections[0].VirtualAddress = 0x1000; sections[0].Misc.VirtualSize = 0x1000;
		sections[0].Characteristics = IMAGE_SCN_MEM_WRITE | IMAGE_SCN_MEM_EXECUTE;
		sections[1].VirtualAddress = 0x2000; sections[1].Misc.VirtualSize = 0x6000;
		sections[1].Characteristics = IMAGE_SCN_MEM_WRITE;
	}
	~Image() { VirtualFree(base, 0, MEM_RELEASE); }
	Settings *settings(size_t offset, int width = 3440, int height = 1440) {
		auto *s = reinterpret_cast<Settings *>(base + offset);
		*s = {}; s->words[0] = 0x10de; s->words[1] = 0x2d59;
		s->words[8] = width; s->words[9] = height; s->words[10] = 180;
		for (unsigned i = 11; i < 16; ++i) s->words[i] = 4;
		return s;
	}
	void protect(size_t offset, DWORD protection) {
		DWORD previous; check(VirtualProtect(base + offset, 4096, protection, &previous) != 0, "protect fixture page");
	}
};

int main() {
	check(known_offset(0x57b2e43b, 0x9bc2000) == 0x716283c, "retain original verified profile");
	check(known_offset(0x6932e389, 0xa422000) == 0x716bf8c, "updated Ubisoft renderer profile");
	check(known_offset(0x6932e389, 0xa421000) == 0, "updated profile requires matching image size");
	check(known_offset(0x6932e388, 0xa422000) == 0, "nearby timestamp does not inherit profile");
	check(known_offset(0x57b2e43b, 0x716283c) == 0, "truncated original image rejected");
	Image image;
	auto *render = image.settings(0x2100);
	auto *display = image.settings(0x3100);
	image.settings(0x1100); // Executable section is never searched.
	image.settings(0x4100); image.protect(0x4000, PAGE_READONLY);
	image.settings(0x5100); image.protect(0x5000, PAGE_NOACCESS);
	image.settings(0x6100)->words[1] = 123; // Different GPU.
	image.settings(0x6200)->words[9] = 0;
	image.settings(0x6300)->words[11] = 0x3f800000;
	image.settings(0x6400)->words[10] = 5000;
	Lookup lookup;
	Settings render_before = *render, display_before = *display;
	check(lookup.scan(image.base, 65536, 0x10de, 0x2d59), "find moved settings without timestamp/RVA");
	check(lookup.candidates.size() == 2, "exclude code, read-only/noaccess pages, wrong GPU and invalid layouts");
	check(!std::memcmp(&render_before, render, sizeof(Settings)) && !std::memcmp(&display_before, display, sizeof(Settings)), "scan makes no writes");
	check(!lookup.observe_all(0x10de, 0x2d59, 3440, 1440), "native-size duplicates never unlock");
	check(!lookup.observe_all(0x10de, 0x2d59, 3440, 1440), "repeated static matches never unlock");
	render->words[8] = 1720; render->words[9] = 720;
	check(!lookup.observe_all(0x10de, 0x2d59, 1720, 720), "one changed observation is insufficient");
	check(!lookup.observe_all(0x10de, 0x2d59, 1280, 720), "mismatching render target interrupts confirmation");
	check(!lookup.observe_all(0x10de, 0x2d59, 1720, 720), "restart confirmation after mismatch");
	check(lookup.observe_all(0x10de, 0x2d59, 1720, 720) == reinterpret_cast<int *>(&render->words[8]), "unique render block follows observed resize");
	check(display->width() == 3440 && display->height() == 1440, "display copy remains untouched");
	Settings readback;
	check(!read(reinterpret_cast<int *>(image.base + 0x5120), readback), "unreadable candidate rejected");
	check(!read(nullptr, readback), "null candidate rejected");
	check(!writable(image.base + 0x3ff0, 64), "reject block crossing a protection boundary");

	// Identical copies that both follow a resize remain ambiguous.
	render->words[8] = display->words[8] = 3440;
	render->words[9] = display->words[9] = 1440;
	lookup.scan(image.base, 65536, 0x10de, 0x2d59);
	lookup.observe_all(0x10de, 0x2d59, 3440, 1440);
	render->words[8] = display->words[8] = 1720;
	render->words[9] = display->words[9] = 720;
	lookup.observe_all(0x10de, 0x2d59, 1720, 720);
	check(!lookup.observe_all(0x10de, 0x2d59, 1720, 720), "multiple moving candidates stay disabled");

	for (auto size : { std::pair<int,int>{1920,1080}, {2560,1440}, {3440,1440}, {3840,2160}, {5120,1440}, {1200,1920} }) {
		Settings s = render_before; s.words[8] = size.first; s.words[9] = size.second;
		Candidate candidate;
		check(plausible(s, 0x10de, 0x2d59), "accept validated dimensions without an aspect-ratio assumption");
		check(!observe(candidate, s, size.first, size.second), "seed dimensions do not authorize writes");
		s.words[8] /= 2; s.words[9] /= 2;
		if (s.width() >= 640 && s.height() >= 360) {
			check(!observe(candidate, s, s.width(), s.height()), "wait for resize confirmation");
			check(observe(candidate, s, s.width(), s.height()), "confirm resized dimensions");
		}
	}
	check(!lookup.scan(image.base, 80, 0x10de, 0x2d59), "tiny image header rejected");
	image.nt->Signature = 0;
	check(!lookup.scan(image.base, 65536, 0x10de, 0x2d59), "invalid PE signature rejected");
	image.nt->Signature = IMAGE_NT_SIGNATURE;
	image.nt->FileHeader.NumberOfSections = 97;
	check(!lookup.scan(image.base, 65536, 0x10de, 0x2d59), "invalid section count rejected");
	image.nt->FileHeader.NumberOfSections = 2;
	IMAGE_FIRST_SECTION(image.nt)[1].Misc.VirtualSize = 0xffffffff;
	check(!lookup.scan(image.base, 65536, 0x10de, 0x2d59), "out-of-image section rejected");
	Image crowded;
	for (unsigned i = 0; i < 65; ++i) crowded.settings(0x2100 + i * 64);
	check(!lookup.scan(crowded.base, 65536, 0x10de, 0x2d59) && lookup.overflow && lookup.candidates.empty(), "candidate budget overflow fails closed");
	std::printf("PASS: %u resolution lookup checks\n", checks);
}
