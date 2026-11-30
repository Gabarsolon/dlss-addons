// Development ABI. Changes here or in dev_loader.cpp need a game restart.
// Rendering, shader recognition and the overlay stay in the reloadable core.
#pragma once
#include <imgui.h>
#include <reshade.hpp>
#include <cstdint>

namespace wddev {
constexpr uint32_t kVersion = 1;
struct Host
{
	HMODULE owner, reshade;
	const wchar_t *dir;
	const imgui_function_table *imgui;
};
template <reshade::addon_event Event>
using Callback = typename reshade::addon_event_traits<Event>::decl;

struct Core
{
	uint32_t version, size;
	bool (*start)(const Host *);
	void (*stop)();
	Callback<reshade::addon_event::init_pipeline> init_pipeline;
	Callback<reshade::addon_event::destroy_pipeline> destroy_pipeline;
	Callback<reshade::addon_event::destroy_device> destroy_device;
	Callback<reshade::addon_event::draw> draw;
	Callback<reshade::addon_event::draw_indexed> draw_indexed;
	Callback<reshade::addon_event::draw_or_dispatch_indirect> indirect;
	Callback<reshade::addon_event::dispatch> dispatch;
	Callback<reshade::addon_event::reshade_present> present;
	void (*overlay)(reshade::api::effect_runtime *);
};
using GetCore = const Core *(*)(uint32_t, uint32_t);
}
