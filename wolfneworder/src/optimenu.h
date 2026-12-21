// Included by core.cpp after dlss.h, used only when OptiScaler is installed. OptiScaler draws its menu into a DXGI
// swapchain, and this game presents through OpenGL. This gives it one: a small window presented from
// the private D3D11 device DLSS runs on. The render thread creates, pumps, presents and destroys it,
// because the immediate context belongs to that thread.
#pragma once
#include <dxgi.h>

namespace optimenu
{
using Microsoft::WRL::ComPtr;
constexpr LONG kWidth = 1280, kHeight = 960;
HWND window = nullptr;
ComPtr<IDXGISwapChain> chain;
ComPtr<ID3D11RenderTargetView> target;

// Hides the window and never destroys it: OptiScaler takes the destruction of the window it is
// attached to as the game shutting down. The next open(), also from a reloaded core, reuses it.
void close()
{
	target.Reset(); chain.Reset();
	if (window && IsWindow(window)) ShowWindow(window, SW_HIDE);
	window = nullptr;
}

HWND find_existing(const wchar_t *name)
{
	for (HWND h = nullptr; (h = FindWindowExW(nullptr, h, name, nullptr)) != nullptr;)
	{
		DWORD process = 0;
		const DWORD thread = GetWindowThreadProcessId(h, &process);
		if (process == GetCurrentProcessId() && thread == GetCurrentThreadId()) return h;
	}
	return nullptr;
}

bool open(ID3D11Device *device, void (*log)(const char *, ...))
{
	// DefWindowProcW as the window procedure: nothing in user32 points into this DLL after a hot swap.
	WNDCLASSW wc{};
	wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr);
	wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)); wc.lpszClassName = L"WnoOptiScalerMenu";
	RegisterClassW(&wc); // fails harmlessly when an earlier core registered it
	constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
	RECT r{ 0, 0, kWidth, kHeight }; AdjustWindowRect(&r, style, FALSE);
	window = find_existing(wc.lpszClassName);
	if (!window) window = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"OptiScaler menu: click here, then press Insert", style,
		40, 40, r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
	if (!window) { log("optimenu: window failed (%lu)", GetLastError()); return false; }
	EnableMenuItem(GetSystemMenu(window, FALSE), SC_CLOSE, MF_BYCOMMAND | MF_GRAYED); // no X: see close()
	ComPtr<IDXGIFactory1> factory;
	HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
	DXGI_SWAP_CHAIN_DESC desc{};
	desc.BufferDesc.Width = kWidth; desc.BufferDesc.Height = kHeight; desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.SampleDesc.Count = 1; desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; desc.BufferCount = 2;
	desc.OutputWindow = window; desc.Windowed = TRUE; desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
	if (SUCCEEDED(hr)) hr = factory->CreateSwapChain(device, &desc, &chain);
	if (SUCCEEDED(hr)) hr = factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
	ComPtr<ID3D11Texture2D> buffer;
	if (SUCCEEDED(hr)) hr = chain->GetBuffer(0, IID_PPV_ARGS(&buffer));
	if (SUCCEEDED(hr)) hr = device->CreateRenderTargetView(buffer.Get(), nullptr, &target);
	if (FAILED(hr)) { log("optimenu: swapchain failed 0x%08x", hr); close(); return false; }
	ShowWindow(window, SW_SHOWMINNOACTIVE); // starts minimized, without taking the focus from the game
	log("optimenu: window open");
	return true;
}

// Once per game frame. Returns false when the window is gone (or was never opened).
bool frame(ID3D11DeviceContext *ctx)
{
	MSG msg;
	while (window && IsWindow(window) && PeekMessageW(&msg, window, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
	if (!window || !IsWindow(window)) { close(); return false; }
	// It is topmost, to stay visible over the borderless game: minimize it when the user clicks elsewhere.
	static bool focused = false;
	if (GetForegroundWindow() == window) focused = true;
	else if (focused) { focused = false; if (!IsIconic(window)) ShowWindow(window, SW_SHOWMINNOACTIVE); }
	if (IsIconic(window)) return true;
	const float grey[4] = { 0.08f, 0.08f, 0.08f, 1.0f };
	ctx->ClearRenderTargetView(target.Get(), grey);
	chain->Present(0, 0);
	return true;
}
}
