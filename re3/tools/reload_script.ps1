# Development only: reloads reframework\autorun\re3dlaa.lua in the running game, in place of
# REFramework's "Reset scripts" button. Needs the dev runner reframework\autorun\re3_rpc.lua.
#
# REFramework has no Lua call that resets scripts, and a registered callback cannot be removed,
# so every copy loaded before keeps running. Copies loaded by this tool check a generation number
# and go quiet once a newer one loads. Copies from before (the one autorun loaded at game start,
# or one pasted into the runner by hand) are only kept from setting Image Quality: their SSAO
# switch stays until a real reset or a restart.
param(
    [Parameter(Mandatory)] [string] $Game,
    [string] $Script = (Join-Path $PSScriptRoot '..\reframework\autorun\re3dlaa.lua')
)
$ErrorActionPreference = 'Stop'
$data = Join-Path $Game 'reframework\data'
if (-not (Test-Path (Join-Path $Game 'reframework\autorun\re3_rpc.lua'))) { throw 'The dev runner re3_rpc.lua is not in reframework\autorun.' }
$body = [IO.File]::ReadAllText((Resolve-Path $Script))
# Long bracket level that the script text does not contain.
$level = 0; while ($body.Contains(']' + ('=' * $level) + ']')) { $level++ }
$eq = '=' * $level

$chunk = @"
_G.re3dlaa_generation = (_G.re3dlaa_generation or 0) + 1
local generation = _G.re3dlaa_generation
local function current() return generation == _G.re3dlaa_generation end

-- Older copies reach sdk.call_native_func through _G: from now on only the newest copy may set Image Quality.
if not _G.re3dlaa_call_native then
    local original = sdk.call_native_func
    _G.re3dlaa_call_native = original
    sdk.call_native_func = function(object, definition, name, ...)
        if name == "set_ImageQualityRate" then return nil end
        return original(object, definition, name, ...)
    end
end
local call_native = _G.re3dlaa_call_native

local own_sdk = setmetatable({
    call_native_func = function(object, definition, name, ...)
        if name == "set_ImageQualityRate" and not current() then return nil end
        return call_native(object, definition, name, ...)
    end,
}, { __index = sdk })
local own_re = setmetatable({
    on_frame = function(f) re.on_frame(function(...) if current() then return f(...) end end) end,
    on_pre_application_entry = function(entry, f)
        re.on_pre_application_entry(entry, function(...) if current() then return f(...) end end)
    end,
    on_application_entry = function(entry, f)
        re.on_application_entry(entry, function(...) if current() then return f(...) end end)
    end,
}, { __index = re })

local text = [$eq[
$body
]$eq]
local chunk, err = load(text, "re3dlaa.lua", "t", setmetatable({ sdk = own_sdk, re = own_re }, { __index = _G }))
if not chunk then error(err) end
chunk()
out("re3dlaa.lua reloaded, generation " .. generation)
-- $(Get-Date -Format o)
"@
[IO.File]::WriteAllText((Join-Path $data 're3_rpc.lua'), $chunk)
$result = Join-Path $data 're3_rpc_out.txt'
for ($i = 0; $i -lt 50; $i++) {
    Start-Sleep -Milliseconds 100
    $text = Get-Content $result -Raw -ErrorAction SilentlyContinue
    if ($text -and $text.Contains('reloaded, generation') -and (Get-Item $result).LastWriteTime -gt (Get-Date).AddSeconds(-6)) { break }
}
Get-Content $result
