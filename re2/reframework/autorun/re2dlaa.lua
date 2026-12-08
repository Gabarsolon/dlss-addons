-- Sets Resident Evil 2's render scale (Image Quality) to the preset chosen in the
-- RE2 DLSS ReShade overlay. The add-on writes "<rate> <heartbeat>" to
-- reframework/data/re2dlaa_scale.txt; rate 0 leaves the game's own setting.
-- Nothing is overridden unless the heartbeat is moving, so a file left behind
-- by a closed or removed add-on has no effect.

local type_def = sdk.find_type_definition("via.render.RenderConfig")
local original = nil -- the game's rate before the first override
local last_beat, stale, frame = nil, 0, 0
local want, live = 0, false

re.on_frame(function()
    frame = frame + 1
    if frame % 15 ~= 0 or not type_def then return end
    pcall(function()
        local config = sdk.get_native_singleton("via.render.RenderConfig")
        if not config then return end

        local ok, text = pcall(fs.read, "re2dlaa_scale.txt")
        local rate, beat = (ok and text or ""):match("([%d%.]+)%s+(%d+)")
        if beat and beat ~= last_beat then
            live = last_beat ~= nil
            last_beat, want, stale = beat, tonumber(rate) or 0, 0
        else
            stale = stale + 1
            if stale > 20 then live = false end
        end

        local current = sdk.call_native_func(config, type_def, "get_ImageQualityRate")
        if live and want > 0 then
            if original == nil then original = current end
            if math.abs(current - want) > 0.001 then
                sdk.call_native_func(config, type_def, "set_ImageQualityRate", want)
            end
        elseif original ~= nil then
            sdk.call_native_func(config, type_def, "set_ImageQualityRate", original)
            original = nil
        end
        -- Tells the overlay the script is running.
        fs.write("re2dlaa_status.txt", last_beat or "0")
    end)
end)
