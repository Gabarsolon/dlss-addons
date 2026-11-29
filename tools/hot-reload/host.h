// Shared by the loader (the ReShade add-on) and the swappable core.
// A change here or in loader.cpp needs a game restart; core.cpp does not.
#pragma once
#include <d3d11.h>
#include <cstdint>

struct Host
{
	wchar_t dir[MAX_PATH];    // folder of the add-on, for logs and captures
	unsigned long long frame; // presents so far
	int enabled;              // overlay checkbox
	float value[8];           // spare sliders, so new settings need no restart
	char status[256];         // written by the core, shown in the overlay
};

// A draw of the pixel shader with this FNV-1a hash of its bytecode is about to
// run. Return true to skip it. May be called for deferred contexts, from other
// threads.
using core_draw_fn = bool (*)(ID3D11DeviceContext *, uint32_t, Host *);
// Another copy of the core takes over: release everything.
using core_stop_fn = void (*)();
