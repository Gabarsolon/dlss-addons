-- Development only (not in the release). Writes, once per render scale seen, to
-- reframework/data/re2dlaa_dump_<rate>.txt: the plain number/boolean getters of RenderConfig,
-- and of every scene component whose type is in `candidates`. Only getters that return a basic
-- type are called. re2dlaa_types.txt lists the members of the candidate types (reflection only).
local safe_types = {
    ["System.Single"] = true, ["System.Double"] = true, ["System.Int32"] = true,
    ["System.UInt32"] = true, ["System.Boolean"] = true, ["System.Int64"] = true,
    ["System.UInt64"] = true, ["System.Int16"] = true, ["System.Byte"] = true,
}
local candidates = {
    "via.effect.QualitySettings", "via.effect.QualitySettingsProxy", "via.render.GlobalLodSettings",
    "via.render.GlobalLodParameter", "via.render.LodParameter", "via.render.LodFactor",
    "via.render.MultiResolution", "via.render.SSAOControl", "via.render.GeometryAOControl",
    "via.render.ShadowQualityControl", "via.render.DisplaySettings", "via.render.SceneOptimizerMeshConfig",
    "via.render.PrimitiveCulling", "via.render.GpuCullingSystem", "via.render.StreamingManager",
    "via.effect.detail.PlayerManager", "via.effect.detail.ActionExecutionManager",
    "via.render.DefaultResolution", "via.render.GlobalLodSettings",
}
local frame, done, wrote_types = 0, {}, false

local function try(f, ...)
    local ok, a = pcall(f, ...)
    if ok then return a end
    return nil
end

local function members(def)
    local lines = {}
    for _, m in ipairs(def:get_methods()) do
        local ret = m:get_return_type()
        lines[#lines + 1] = string.format("  method %s(%d) -> %s", m:get_name(), m:get_num_params(), ret and ret:get_full_name() or "?")
    end
    for _, f in ipairs(def:get_fields()) do
        local t = f:get_type()
        lines[#lines + 1] = string.format("  field %s : %s", f:get_name(), t and t:get_full_name() or "?")
    end
    return lines
end

local function write_types()
    local out = {}
    for _, name in ipairs(candidates) do
        local def = sdk.find_type_definition(name)
        out[#out + 1] = "# " .. name .. (def and "" or ": no such type")
        if def then
            for _, line in ipairs(members(def)) do out[#out + 1] = line end
            local single = try(sdk.get_managed_singleton, name) or try(sdk.get_native_singleton, name)
            out[#out + 1] = "  singleton: " .. tostring(single ~= nil)
        end
    end
    fs.write("re2dlaa_types.txt", table.concat(out, "\n"))
end

-- A singleton is managed (obj:call) or native (sdk.call_native_func); remember which.
local function get_singleton(name)
    local def = sdk.find_type_definition(name)
    if not def then return nil end
    local obj = try(sdk.get_managed_singleton, name)
    if obj then return { obj = obj, def = def, native = false } end
    obj = try(sdk.get_native_singleton, name)
    if obj then return { obj = obj, def = def, native = true } end
    return nil
end
local function invoke(s, method, ...)
    if s.native then return sdk.call_native_func(s.obj, s.def, method, ...) end
    return s.obj:call(method, ...)
end

local function dump_object(lines, label, obj, def)
    lines[#lines + 1] = "# " .. label
    local s = obj.obj and obj or { obj = obj, def = def, native = false }
    for _, m in ipairs(def:get_methods()) do
        local mname = m:get_name()
        local ret = m:get_return_type()
        if mname:sub(1, 4) == "get_" and m:get_num_params() == 0 and ret and safe_types[ret:get_full_name()] then
            local ok, value = pcall(invoke, s, mname)
            if ok then lines[#lines + 1] = string.format("%s.%s = %s", label, mname:sub(5), tostring(value)) end
        end
    end
end

local function scene_components(name)
    local def = sdk.find_type_definition(name)
    if not def then return {} end
    local mgr = try(sdk.get_native_singleton, "via.SceneManager")
    local mgr_def = sdk.find_type_definition("via.SceneManager")
    local scene = mgr and mgr_def and try(sdk.call_native_func, mgr, mgr_def, "get_CurrentScene")
    if not scene then return {} end
    local found = try(function() return scene:call("findComponents(System.Type)", def:get_runtime_type()) end)
    if not found then return {} end
    local list = try(function() return found:get_elements() end) or {}
    return list, def
end

local function dump(rate)
    local lines = { string.format("rate %.4f", rate) }
    local config = sdk.get_native_singleton("via.render.RenderConfig")
    local config_def = sdk.find_type_definition("via.render.RenderConfig")
    for _, m in ipairs(config_def:get_methods()) do
        local mname, ret = m:get_name(), m:get_return_type()
        if mname:sub(1, 4) == "get_" and m:get_num_params() == 0 and ret and safe_types[ret:get_full_name()] then
            local ok, value = pcall(sdk.call_native_func, config, config_def, mname)
            if ok then lines[#lines + 1] = string.format("RenderConfig.%s = %s", mname:sub(5), tostring(value)) end
        end
    end
    for _, name in ipairs(candidates) do
        local single = get_singleton(name)
        if single then dump_object(lines, name .. " (" .. (single.native and "native" or "managed") .. " singleton)", single, single.def) end
        local list, def = scene_components(name)
        local count = 0
        for _, obj in ipairs(list) do
            count = count + 1
            if count <= 2 then dump_object(lines, name .. "#" .. count, obj, def) end
        end
        if count > 0 then lines[#lines + 1] = string.format("# %s: %d components", name, count) end
    end
    fs.write(string.format("re2dlaa_dump_%.2f.txt", rate), table.concat(lines, "\n"))
end

-- re2dlaa_tweaks.txt: lines "<key> <value>"; "-" puts the game's own value back.
local originals = {}
local function ssao()
    local list, def = scene_components("via.render.SSAOControl")
    if list[1] then return { obj = list[1], def = def, native = false } end
end
local function effects() return get_singleton("via.effect.QualitySettings") end
local function lod() return get_singleton("via.render.GlobalLodSettings") end
local setters = {
    ssao_half = function(v) return ssao(), "HalfResolution", v ~= 0 end,
    ssao_interleave = function(v) return ssao(), "Interleave", v ~= 0 end,
    ssao_projection = function(v) return ssao(), "AOProjectionScale", v end,
    ssao_radius = function(v) return ssao(), "AORadius", v end,
    ssao_intensity = function(v) return ssao(), "AOIntensity", v end,
    fx_spawn = function(v) return effects(), "SpawnVolumeRatio", v end,
    fx_action_cutoff = function(v) return effects(), "ActionCutOff", v ~= 0 end,
    fx_collision_cutoff = function(v) return effects(), "CollisionCutOff", v ~= 0 end,
    fx_soft_cutoff = function(v) return effects(), "SoftParticleCutOff", v ~= 0 end,
    fx_downlevel = function(v) return effects(), "DownLevelLighting", v ~= 0 end,
    lod_max = function(v) return lod(), "MaxLodProjectedAreaSize", v end,
    lod_min = function(v) return lod(), "MinLodProjectedAreaSize", v end,
}
local function apply_tweaks()
    local ok, text = pcall(fs.read, "re2dlaa_tweaks.txt")
    if not ok or not text then return end
    local report = {}
    for key, value in text:gmatch("(%w+_%w+)%s+(%S+)") do
        local setter = setters[key]
        if setter then
            local restore = value == "-"
            -- The engine's setters take floats; a Lua integer would arrive as a tiny denormal.
            local obj, prop, converted = setter((tonumber(value) or 0) + 0.0)
            if obj then
                local getter = "get_" .. prop
                if originals[key] == nil then originals[key] = invoke(obj, getter) end
                local target = restore and originals[key] or converted
                local current = invoke(obj, getter)
                if current ~= target and not (type(current) == "number" and math.abs(current - target) < 1e-4) then
                    invoke(obj, "set_" .. prop, target)
                end
                report[#report + 1] = string.format("%s=%s (game %s)", key, tostring(invoke(obj, getter)), tostring(originals[key]))
            else
                report[#report + 1] = key .. ": object not found"
            end
        end
    end
    fs.write("re2dlaa_tweaks_status.txt", table.concat(report, "\n"))
end

re.on_frame(function()
    frame = frame + 1
    if frame % 20 == 0 then pcall(apply_tweaks) end
    if frame % 90 ~= 0 then return end
    pcall(function()
        if not wrote_types then wrote_types = true; write_types() end
        local def = sdk.find_type_definition("via.render.RenderConfig")
        local config = sdk.get_native_singleton("via.render.RenderConfig")
        if not (def and config) then return end
        local rate = sdk.call_native_func(config, def, "get_ImageQualityRate")
        local key = string.format("%.2f", rate)
        if not done[key] then
            done[key] = true
            dump(rate)
        end
    end)
end)
