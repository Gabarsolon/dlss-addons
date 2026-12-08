-- Development only. Dumps the fields (name, type and, for plain numbers and booleans, the value)
-- and the method names of a few managed scene components to reframework/data/re2dlaa_fields.txt,
-- 5 seconds after the script loads and then every 10 seconds, so values can be seen live.
local targets = {
    "offline.qc.GpuQualityPerformanceBalancer", "offline.qc.CpuQualityPerformanceBalancer",
    "offline.posteffect.SSAOController", "offline.posteffect.SSRController",
    "offline.effect.script.EffectManager", "offline.effect.script.EsEffectOccupancyManager",
}
local basic = {
    ["System.Single"] = true, ["System.Double"] = true, ["System.Int32"] = true, ["System.UInt32"] = true,
    ["System.Boolean"] = true, ["System.Int64"] = true, ["System.Byte"] = true, ["System.Int16"] = true,
}
local frame = 0

local function try(f, ...)
    local ok, a = pcall(f, ...)
    if ok then return a end
end

local function first_component(name)
    local mgr = try(sdk.get_native_singleton, "via.SceneManager")
    local mgr_def = sdk.find_type_definition("via.SceneManager")
    local scene = mgr and try(sdk.call_native_func, mgr, mgr_def, "get_CurrentScene")
    local def = sdk.find_type_definition(name)
    if not (scene and def) then return nil, def end
    local found = try(function() return scene:call("findComponents(System.Type)", def:get_runtime_type()) end)
    local list = found and try(function() return found:get_elements() end) or {}
    return list[1], def
end

local function lod_types(out)
    for _, name in ipairs({ "offline.effect.script.EffectManager.LODData", "offline.effect.script.EffectManager.ContainerManager",
        "via.render.SSRControl.SSRResolvePointNum" }) do
        local def = sdk.find_type_definition(name)
        out[#out + 1] = "## type " .. name .. (def and "" or " (not found)")
        if def then
            for _, f in ipairs(def:get_fields()) do
                local t = f:get_type()
                out[#out + 1] = string.format("   %s : %s", f:get_name(), t and t:get_full_name() or "?")
            end
        end
    end
    local obj = first_component("offline.effect.script.EffectManager")
    if obj then
        for _, fname in ipairs({ "_ObjectEffectManager", "_EnviromentEffectManager" }) do
            local ok, sub = pcall(function() return obj:get_field(fname) end)
            out[#out + 1] = string.format("## read %s: ok=%s type=%s", fname, tostring(ok), type(sub))
            if ok and sub ~= nil then
                local info_def = sdk.find_type_definition("offline.effect.script.EffectManager.LODInfo")
                if info_def and fname == "_ObjectEffectManager" then
                    out[#out + 1] = "## type LODInfo"
                    for _, f in ipairs(info_def:get_fields()) do
                        local t = f:get_type()
                        out[#out + 1] = string.format("   %s : %s", f:get_name(), t and t:get_full_name() or "?")
                    end
                end
                local ok3, list = pcall(function() return sub:get_field("LODLevels") end)
                local count = ok3 and list and try(function() return list:call("get_Count") end) or 0
                out[#out + 1] = string.format("   %s LODLevels count=%s", fname, tostring(count))
                for i = 0, (count or 0) - 1 do
                    local item = try(function() return list:call("get_Item", i) end)
                    local idef = item and try(function() return item:get_type_definition() end)
                    if idef then
                        local parts = {}
                        for _, f in ipairs(idef:get_fields()) do
                            local ok4, v = pcall(function() return item:get_field(f:get_name()) end)
                            parts[#parts + 1] = f:get_name() .. "=" .. tostring(ok4 and v or "?")
                        end
                        out[#out + 1] = string.format("   level %d: %s", i, table.concat(parts, " "))
                    end
                end
            end
        end
    end
end

local function parents(out)
    for _, name in ipairs({ "offline.qc.GpuQualityPerformanceBalancer", "offline.qc.CpuQualityPerformanceBalancer" }) do
        local obj, def = first_component(name)
        local level = def and try(function() return def:get_parent_type() end)
        local depth = 0
        while level and depth < 4 do
            local lname = level:get_full_name()
            out[#out + 1] = string.format("## parent of %s: %s", name, lname)
            if lname:find("^via%.Component$") or lname:find("^System%.Object$") or lname:find("^via%.Object$") then break end
            for _, f in ipairs(level:get_fields()) do
                local t = f:get_type()
                local tname = t and t:get_full_name() or "?"
                local value = ""
                if obj and basic[tname] then
                    local ok, v = pcall(function() return obj:get_field(f:get_name()) end)
                    if ok then value = " = " .. tostring(v) end
                end
                out[#out + 1] = string.format("   field %s : %s%s", f:get_name(), tname, value)
            end
            local names = {}
            for _, m in ipairs(level:get_methods()) do names[#names + 1] = m:get_name() end
            out[#out + 1] = "   methods: " .. table.concat(names, ", ")
            level = try(function() return level:get_parent_type() end)
            depth = depth + 1
        end
    end
end

-- Live state of the quality balancers: the inner Balancer object, its controllers and counters.
local function dump_fields(out, label, obj, depth)
    local def = try(function() return obj:get_type_definition() end)
    if not def then out[#out + 1] = label .. ": no type"; return end
    out[#out + 1] = string.format("%s (%s)", label, def:get_full_name())
    local level = def
    while level and level:get_full_name() ~= "System.Object" do
        for _, f in ipairs(level:get_fields()) do
            local t = f:get_type()
            local tname = t and t:get_full_name() or "?"
            local ok, v = pcall(function() return obj:get_field(f:get_name()) end)
            if basic[tname] then
                out[#out + 1] = string.format("   %s : %s = %s", f:get_name(), tname, tostring(ok and v or "?"))
            elseif ok and v ~= nil and depth > 0 and tname:find("^offline%.") and not tname:find("List") then
                dump_fields(out, "   >> " .. f:get_name(), v, depth - 1)
            elseif ok and v ~= nil and tname:find("List") then
                local count = try(function() return v:call("get_Count") end)
                out[#out + 1] = string.format("   %s : %s count=%s", f:get_name(), tname, tostring(count))
            end
        end
        level = try(function() return level:get_parent_type() end)
    end
end

local function balancers(out)
    out[#out + 1] = "#### balancers at " .. os.date("%H:%M:%S")
    local rate = try(function()
        local def = sdk.find_type_definition("via.render.RenderConfig")
        return sdk.call_native_func(sdk.get_native_singleton("via.render.RenderConfig"), def, "get_ImageQualityRate")
    end)
    out[#out + 1] = "ImageQualityRate = " .. tostring(rate)
    for _, name in ipairs({ "offline.qc.GpuQualityPerformanceBalancer", "offline.qc.CpuQualityPerformanceBalancer" }) do
        local obj = first_component(name)
        if obj then
            local inner = try(function() return obj:get_field("<Balancer>k__BackingField") end)
            out[#out + 1] = "-- " .. name
            if inner then
                dump_fields(out, "Balancer", inner, 2)
                local list = try(function() return inner:get_field("ControlTargetList") end)
                local node = list and try(function() return list:call("get_First") end)
                local n = 0
                while node and n < 20 do
                    local target = try(function() return node:call("get_Value") end)
                    if target then dump_fields(out, string.format("   target %d", n), target, 1) end
                    node = try(function() return node:call("get_Next") end)
                    n = n + 1
                end
            end
        end
    end
    return rate
end

local function run()
    local out = {}
    local bal = {}
    local rate = balancers(bal)
    if rate then fs.write(string.format("re2dlaa_bal_%.2f.txt", rate), table.concat(bal, "\n")) end
    for _, line in ipairs(bal) do out[#out + 1] = line end
    parents(out)
    lod_types(out)
    for _, name in ipairs(targets) do
        local obj, def = first_component(name)
        out[#out + 1] = "# " .. name .. (def and "" or " (no such type)") .. (obj and "" or " (no instance)")
        if obj and def then
            for _, f in ipairs(def:get_fields()) do
                local t = f:get_type()
                local tname = t and t:get_full_name() or "?"
                local value = ""
                if basic[tname] then
                    local ok, v = pcall(function() return obj:get_field(f:get_name()) end)
                    if ok then value = " = " .. tostring(v) end
                end
                out[#out + 1] = string.format("  field %s : %s%s", f:get_name(), tname, value)
                -- One level into LOD data and quality parameter structures.
                if tname:find("LODData") or tname:find("QualityControl") or tname:find("Lod") then
                    local ok, sub = pcall(function() return obj:get_field(f:get_name()) end)
                    local sub_def = ok and sub and try(function() return sub:get_type_definition() end)
                    if sub_def then
                        for _, sf in ipairs(sub_def:get_fields()) do
                            local st = sf:get_type()
                            local stname = st and st:get_full_name() or "?"
                            local sv = ""
                            if basic[stname] then
                                local ok2, v2 = pcall(function() return sub:get_field(sf:get_name()) end)
                                if ok2 then sv = " = " .. tostring(v2) end
                            end
                            out[#out + 1] = string.format("      %s.%s : %s%s", f:get_name(), sf:get_name(), stname, sv)
                        end
                    end
                end
            end
            local names = {}
            for _, m in ipairs(def:get_methods()) do names[#names + 1] = m:get_name() end
            out[#out + 1] = "  methods: " .. table.concat(names, ", ")
        end
    end
    fs.write("re2dlaa_fields.txt", table.concat(out, "\n"))
end

-- Every component type in the namespaces below: instance count and the plain fields of the first
-- instance, one file per render scale (after the scale has been stable for 5 seconds), to be diffed.
local interesting = { "^offline%.effect", "^offline%.posteffect", "^offline%.qc", "^offline%.light", "^via%.render", "^via%.effect",
    "^offline%.escape%.posteffect", "^offline%.camera" }
local function dump_all(rate)
    local mgr = try(sdk.get_native_singleton, "via.SceneManager")
    local mgr_def = sdk.find_type_definition("via.SceneManager")
    local scene = mgr and try(sdk.call_native_func, mgr, mgr_def, "get_CurrentScene")
    local base = sdk.find_type_definition("via.Component")
    local found = scene and try(function() return scene:call("findComponents(System.Type)", base:get_runtime_type()) end)
    local list = found and try(function() return found:get_elements() end) or {}
    local counts, first = {}, {}
    for _, c in ipairs(list) do
        local def = try(function() return c:get_type_definition() end)
        local name = def and def:get_full_name()
        if name then
            local wanted = false
            for _, p in ipairs(interesting) do if name:find(p) then wanted = true break end end
            if wanted then
                counts[name] = (counts[name] or 0) + 1
                if not first[name] then first[name] = { c, def } end
            end
        end
    end
    local names = {}
    for name in pairs(counts) do names[#names + 1] = name end
    table.sort(names)
    local out = { string.format("rate %.4f, %d types", rate, #names) }
    for _, name in ipairs(names) do
        out[#out + 1] = string.format("# %s count=%d", name, counts[name])
        local obj, def = first[name][1], first[name][2]
        local level = def
        while level and level:get_full_name() ~= "System.Object" and level:get_full_name() ~= "via.Component" do
            for _, f in ipairs(level:get_fields()) do
                local t = f:get_type()
                if t and basic[t:get_full_name()] then
                    local ok, v = pcall(function() return obj:get_field(f:get_name()) end)
                    if ok then
                        local text = tostring(v)
                        if type(v) == "number" then text = string.format("%.5g", v) end
                        out[#out + 1] = string.format("%s.%s = %s", name, f:get_name(), text)
                    end
                end
            end
            level = try(function() return level:get_parent_type() end)
        end
    end
    fs.write(string.format("re2dlaa_all_%.2f.txt", rate), table.concat(out, "\n"))

    -- Every instance of the effect related types, by game object name, with all plain fields.
    local inst = { string.format("rate %.4f", rate) }
    local wanted_types = { ["offline.effect.script.EnvironmentEffectManager"] = true, ["offline.effect.script.ObjectEffectManager"] = true,
        ["via.effect.EffectPlayer"] = true, ["offline.effect.script.EffectInfoHolder"] = true, ["offline.effect.script.EffectEmitZone"] = true,
        ["offline.effect.script.EffectEmitZoneGroup"] = true }
    local lines = {}
    for _, c in ipairs(list) do
        local def = try(function() return c:get_type_definition() end)
        local name = def and def:get_full_name()
        if name and wanted_types[name] then
            local go = try(function() return c:call("get_GameObject") end)
            local goname = go and try(function() return go:call("get_Name") end) or "?"
            local parts = {}
            local level = def
            while level and level:get_full_name() ~= "System.Object" and level:get_full_name() ~= "via.Component" do
                for _, f in ipairs(level:get_fields()) do
                    local t = f:get_type()
                    if t and basic[t:get_full_name()] then
                        local ok, v = pcall(function() return c:get_field(f:get_name()) end)
                        if ok then
                            local text = type(v) == "number" and string.format("%.4g", v) or tostring(v)
                            parts[#parts + 1] = f:get_name():gsub("[<>]", "") .. "=" .. text
                        end
                    end
                end
                level = try(function() return level:get_parent_type() end)
            end
            lines[#lines + 1] = string.format("%s | %s | %s", name:match("[^.]+$"), tostring(goname), table.concat(parts, " "))
        end
    end
    table.sort(lines)
    for _, l in ipairs(lines) do inst[#inst + 1] = l end
    fs.write(string.format("re2dlaa_inst_%.2f.txt", rate), table.concat(inst, "\n"))
end

local last_key, stable, dumped = nil, 0, {}
re.on_frame(function()
    frame = frame + 1
    pcall(function()
        local def = sdk.find_type_definition("via.render.RenderConfig")
        local config = sdk.get_native_singleton("via.render.RenderConfig")
        local rate = sdk.call_native_func(config, def, "get_ImageQualityRate")
        local key = string.format("%.2f", rate)
        if key == last_key then stable = stable + 1 else last_key, stable = key, 0 end
        if stable == 300 and not dumped[key] then
            dumped[key] = true
            dump_all(rate)
        end
    end)
    if frame < 300 or frame % 600 ~= 0 then return end
    pcall(run)
end)
