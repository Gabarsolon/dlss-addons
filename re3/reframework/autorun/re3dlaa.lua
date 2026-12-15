-- Sets Resident Evil 3's render scale (Image Quality) to the preset chosen in the
-- RE3 DLSS ReShade overlay. The add-on writes "<rate> <heartbeat> [full_res_ao] [keep_ssr]" to
-- reframework/data/re3dlaa_scale.txt; rate 0 leaves the game's own setting.
-- With full_res_ao 1 and Image Quality below 100%, the game's SSAO runs at the full
-- render resolution instead of half (it fades on distant detail otherwise).
-- With keep_ssr 1, a rate below 100% is raised so the render height stays at 512 lines:
-- the game skips screen-space reflections below that.
-- Nothing is overridden unless the heartbeat is moving, so a file left behind
-- by a closed or removed add-on has no effect.

local type_def = sdk.find_type_definition("via.render.RenderConfig")
local original = nil -- the game's rate before the first override
local last_beat, stale, frame = nil, 0, 0
local want, live = 0, false
local full_res_ao, ao_active, keep_ssr = false, false, false
local kSSRLines = 512

re.on_frame(function()
    frame = frame + 1
    if frame % 15 ~= 0 or not type_def then return end
    pcall(function()
        local config = sdk.get_native_singleton("via.render.RenderConfig")
        if not config then return end

        local ok, text = pcall(fs.read, "re3dlaa_scale.txt")
        local rate, beat, ao, ssr = (ok and text or ""):match("([%d%.]+)%s+(%d+)%s*(%d*)%s*(%d*)")
        if beat and beat ~= last_beat then
            live = last_beat ~= nil
            last_beat, want, stale = beat, tonumber(rate) or 0, 0
            full_res_ao = ao == "1"
            keep_ssr = ssr == "1"
        else
            stale = stale + 1
            if stale > 20 then live = false end
        end

        local current = sdk.call_native_func(config, type_def, "get_ImageQualityRate")
        if live and want > 0 then
            local target = want
            if keep_ssr and want < 1 then
                -- Output height of the main view; the render height is rate times this.
                local manager = sdk.get_native_singleton("via.SceneManager")
                local view = manager and sdk.call_native_func(manager, sdk.find_type_definition("via.SceneManager"), "get_MainView")
                local size = view and view:call("get_Size")
                if size and size.h and size.h > kSSRLines then
                    target = math.min(1, math.max(want, (kSSRLines + 0.5) / size.h))
                end
            end
            if original == nil then original = current end
            if math.abs(current - target) > 0.0001 then
                sdk.call_native_func(config, type_def, "set_ImageQualityRate", target)
            end
        elseif original ~= nil then
            sdk.call_native_func(config, type_def, "set_ImageQualityRate", original)
            original = nil
        end
        ao_active = live and full_res_ao and current < 0.999
        -- Tells the overlay the script is running.
        fs.write("re3dlaa_status.txt", last_beat or "0")
    end)
end)

-- The game writes the SSAO settings again between BeginRendering and PrepareRendering,
-- so the value is set right before both, every frame. Only a data value of the game's
-- SSAO component changes; with the add-on gone the game restores its own each frame.
local ssao_def = sdk.find_type_definition("via.render.SSAOControl")
local ssao, ssao_frame = nil, -1000
local function full_res_ssao()
    if not ao_active or not ssao_def then return end
    pcall(function()
        if ssao == nil or frame - ssao_frame > 120 then
            ssao_frame = frame
            local manager = sdk.get_native_singleton("via.SceneManager")
            local scene = manager and sdk.call_native_func(manager, sdk.find_type_definition("via.SceneManager"), "get_CurrentScene")
            local found = scene and scene:call("findComponents(System.Type)", ssao_def:get_runtime_type())
            local list = found and found:get_elements() or {}
            ssao = list[1]
        end
        if ssao then ssao:call("set_HalfResolution", false) end
    end)
end
re.on_pre_application_entry("BeginRendering", full_res_ssao)
re.on_pre_application_entry("PrepareRendering", full_res_ssao)
