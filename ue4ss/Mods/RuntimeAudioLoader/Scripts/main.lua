--[[
  RuntimeAudioLoader (by sincerity2103) — Thin UE4SS v3 Lua shim for RuntimeAudioLoader.dll.

  Responsibilities:
    1. Load and initialize `RuntimeAudioLoader.dll` via ABI-neutral `luaopen_RuntimeAudioLoader`
       (zero Lua C ABI coupling).
    2. Register UE4SS console commands:
         runtimeaudioloader_reload — reload RuntimeAudioLoader.ini, rescan configs\*.ini, and rebuild changed pack folders
         runtimeaudioloader_status — write the recorded pack map to RuntimeAudioLoader.log

  This shim does not hook the game.
]]

local TAG = "[RuntimeAudioLoader] "

local function log(msg)
    print(TAG .. tostring(msg) .. "\n")
end

local function resolve_mod_dir()
    local src = debug and debug.getinfo and debug.getinfo(1, "S").source
    if type(src) ~= "string" then
        return nil
    end
    src = src:gsub("^@", ""):gsub("\\", "/")
    local scripts_dir = src:match("^(.*)/[^/]+$")
    if not scripts_dir then
        return nil
    end
    return scripts_dir:match("^(.*)/[^/]+$")
end

local mod_dir = resolve_mod_dir()
if not mod_dir then
    log("ERROR: Unable to resolve mod directory.")
    return
end

local dll_path = (mod_dir .. "/RuntimeAudioLoader.dll"):gsub("/", "\\")

local init_fn, init_err = package.loadlib(dll_path, "luaopen_RuntimeAudioLoader")
if not init_fn then
    log("ERROR: Failed loading RuntimeAudioLoader.dll: " .. tostring(init_err))
    return
end

local ok_init, run_err = pcall(init_fn)
if not ok_init then
    log("ERROR: luaopen_RuntimeAudioLoader failed: " .. tostring(run_err))
    return
end

log("Initialized RuntimeAudioLoader v1.1.0 by sincerity2103 — see RuntimeAudioLoader.log. The HUD init and sound-post detours are native; this script does not RegisterHook.")

local reload_fn = package.loadlib(dll_path, "lua_RuntimeAudioLoader_Reload")
local status_fn = package.loadlib(dll_path, "lua_RuntimeAudioLoader_Status")

if type(RegisterConsoleCommandHandler) == "function" then
    if type(reload_fn) == "function" then
        pcall(RegisterConsoleCommandHandler, "runtimeaudioloader_reload", function()
            local ok, err = pcall(reload_fn)
            if ok then
                log("Reloaded RuntimeAudioLoader.ini, configs\\*.ini, and checked pack folders for changes — see RuntimeAudioLoader.log.")
            else
                log("ERROR: runtimeaudioloader_reload failed: " .. tostring(err))
            end
            return true
        end)
    end

    if type(status_fn) == "function" then
        pcall(RegisterConsoleCommandHandler, "runtimeaudioloader_status", function()
            pcall(status_fn)
            log("Wrote current status to RuntimeAudioLoader.log.")
            return true
        end)
    end
end
