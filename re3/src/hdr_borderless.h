// HDR in a borderless window for the DirectX 12 build, included inside core.cpp's namespace.
// The game allows HDR only in exclusive fullscreen. With this on, its switch to exclusive fullscreen
// becomes a borderless window covering the monitor, and the game is told that the switch happened.
// Two entries of the swap chain's vtable are swapped; no game code is touched. Only calls that come
// through ReShade's proxy (the game's) get the altered answer: DXGI asks itself the same question and
// must hear the truth, or it recurses. Off at every start, so a fault cannot keep the game from starting.
#include <intrin.h>

namespace hdr_borderless {
using GetState = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain *, BOOL *, IDXGIOutput **);
using SetState = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain *, BOOL, IDXGIOutput *);
constexpr size_t kSetSlot = 10, kGetSlot = 11;
// Carries the state from one core to the next when the core is swapped in a running game.
constexpr wchar_t kState[] = L"RE3DLAA_HDR_BORDERLESS";

std::atomic<bool> enabled{false}, pretending{false};
std::atomic<int> inside{0};
void **table = nullptr;
uint64_t device = 0; // of the hooked swap chain
GetState original_get = nullptr;
SetState original_set = nullptr;
int logged = 0;

struct Inside { Inside() { ++inside; } ~Inside() { --inside; } };

bool from_game(void *address)
{
	HMODULE module = nullptr;
	return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		static_cast<LPCWSTR>(address), &module) && (module == g_host.reshade || module == GetModuleHandleW(nullptr));
}

void cover_monitor(HWND window)
{
	MONITORINFO monitor{ sizeof(monitor) };
	if (window == nullptr || !GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor))
		return;
	const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
	const LONG_PTR bare = (style & ~LONG_PTR(WS_OVERLAPPEDWINDOW)) | WS_POPUP;
	if (bare != style)
		SetWindowLongPtrW(window, GWL_STYLE, bare);
	const RECT &r = monitor.rcMonitor;
	SetWindowPos(window, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top,
		SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
}

HRESULT STDMETHODCALLTYPE get_state(IDXGISwapChain *chain, BOOL *fullscreen, IDXGIOutput **target)
{
	const Inside guard;
	const HRESULT result = original_get(chain, fullscreen, target);
	if (pretending && SUCCEEDED(result) && from_game(_ReturnAddress()))
	{
		if (fullscreen != nullptr)
			*fullscreen = TRUE;
		if (target != nullptr && *target == nullptr)
			chain->GetContainingOutput(target); // asks for the state again, from inside DXGI
	}
	return result;
}

HRESULT STDMETHODCALLTYPE set_state(IDXGISwapChain *chain, BOOL fullscreen, IDXGIOutput *target)
{
	const Inside guard;
	if (!enabled || !from_game(_ReturnAddress()))
		return original_set(chain, fullscreen, target);
	DXGI_SWAP_CHAIN_DESC desc{};
	chain->GetDesc(&desc);
	BOOL real = FALSE;
	original_get(chain, &real, nullptr);
	if (logged < 60)
	{
		++logged;
		log("Borderless HDR: the game asks for fullscreen=%d (really %d, pretending %d, in front %d, format %d)", fullscreen, real,
			pretending ? 1 : 0, GetForegroundWindow() == desc.OutputWindow ? 1 : 0, desc.BufferDesc.Format);
	}
	if (!fullscreen)
	{
		pretending = false;
		return original_set(chain, FALSE, nullptr);
	}
	if (real)
		original_set(chain, FALSE, nullptr); // the game resizes the buffers after this call
	cover_monitor(desc.OutputWindow);
	pretending = true;
	return S_OK;
}

bool write_slot(void **slot, void *value)
{
	DWORD protection = 0;
	if (!VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &protection))
		return false;
	InterlockedExchangePointer(slot, value);
	VirtualProtect(slot, sizeof(void *), protection, &protection);
	return true;
}

void hook(void **vtable, SetState set, GetState get)
{
	original_set = set;
	original_get = get;
	table = vtable;
	const bool ok = write_slot(&table[kGetSlot], reinterpret_cast<void *>(&get_state)) &&
		write_slot(&table[kSetSlot], reinterpret_cast<void *>(&set_state));
	log("Borderless HDR: swap chain hooks %s", ok ? "installed" : "failed");
}

// At present. swapchain is ReShade's native IDXGISwapChain. Nothing is touched until the box is ticked.
void install(uint64_t swapchain, uint64_t owner)
{
	device = owner;
	static int presents = 0;
	if (presents < 10 && !enabled)
	{
		// A core that was swapped out leaves its hooks in place (its code stays mapped) and this note.
		++presents;
		wchar_t text[96]{};
		unsigned long long vtable = 0, set = 0, get = 0;
		int pretend = 0;
		if (GetEnvironmentVariableW(kState, text, 96) != 0 &&
			swscanf_s(text, L"%d %llx %llx %llx", &pretend, &vtable, &set, &get) == 4 && vtable != 0 && set != 0 && get != 0)
		{
			SetEnvironmentVariableW(kState, nullptr);
			pretending = pretend != 0;
			enabled = true;
			hook(reinterpret_cast<void **>(vtable), reinterpret_cast<SetState>(set), reinterpret_cast<GetState>(get));
		}
	}
	if (enabled && table == nullptr && swapchain != 0)
	{
		void **const vtable = *reinterpret_cast<void ***>(swapchain);
		hook(vtable, reinterpret_cast<SetState>(vtable[kSetSlot]), reinterpret_cast<GetState>(vtable[kGetSlot]));
	}
}

void unhook()
{
	if (table == nullptr)
		return;
	if (table[kGetSlot] == reinterpret_cast<void *>(&get_state))
		write_slot(&table[kGetSlot], reinterpret_cast<void *>(original_get));
	if (table[kSetSlot] == reinterpret_cast<void *>(&set_state))
		write_slot(&table[kSetSlot], reinterpret_cast<void *>(original_set));
	table = nullptr;
	int waits = 0;
	do // let calls already inside the hooks leave
		Sleep(10);
	while (inside != 0 && ++waits < 100);
}

// The game's device goes away. ReShade may unload the add-on after this, so no hook may stay behind.
void device_gone(uint64_t owner)
{
	if (owner != device)
		return;
	enabled = false;
	pretending = false;
	unhook();
}

// Core stop (development reload only): the next core takes the hooks over at its first present, see install.
void remove()
{
	if (!enabled || table == nullptr)
		return;
	wchar_t text[96];
	swprintf(text, 96, L"%d %llx %llx %llx", pretending ? 1 : 0, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(table)),
		static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(original_set)), static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(original_get)));
	SetEnvironmentVariableW(kState, text);
}

void overlay()
{
	bool on = enabled;
	if (ImGui::Checkbox("Borderless HDR (experimental)", &on))
	{
		enabled = on;
		if (!on)
		{
			pretending = false;
			unhook();
		}
	}
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Tick while the game is in borderless or windowed mode, then turn HDR on in the game's options.\nNeeds HDR enabled in Windows. Off at every start.");
	if (enabled)
		ImGui::Text("Borderless HDR: %s", pretending ? "active" : "waiting for the game to ask for fullscreen");
}
}
