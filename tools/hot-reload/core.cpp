// Example core: put your add-on's work here, rebuild, copy core.dll over the one
// next to the game. This one counts draws, and skips the shader named in
// kSkipHash while the overlay checkbox is on.

#include <cstdio>
#include "host.h"

constexpr uint32_t kSkipHash = 0; // FNV-1a of a pixel shader, 0: skip nothing

static unsigned long long g_frame = 0;
static unsigned g_draws = 0;

extern "C" __declspec(dllexport) bool core_draw(ID3D11DeviceContext *context, uint32_t hash, Host *host)
{
	if (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE)
	{
		if (host->frame != g_frame)
		{
			snprintf(host->status, sizeof(host->status), "%u draws last frame", g_draws);
			g_frame = host->frame;
			g_draws = 0;
		}
		++g_draws;
	}
	return host->enabled && hash == kSkipHash;
}

extern "C" __declspec(dllexport) void core_stop()
{
	// release D3D objects, close files, shut libraries down
}
