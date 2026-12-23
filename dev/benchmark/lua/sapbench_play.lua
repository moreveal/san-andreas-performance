-- Private MoonLoader entry point. The isolated fixture must supply the
-- sapbench_local_client module and explicitly enable native replay.
script_name('SAP benchmark semantic player')

local ffi = require 'ffi'
local player = require 'sapbench_player'

ffi.cdef[[
void* __stdcall GetModuleHandleA(const char* lpModuleName);
void* __stdcall GetProcAddress(void* hModule, const char* lpProcName);
typedef int (__cdecl *SapBenchLuaReplayPump)(uint32_t firstSequence, uint32_t lastSequence);
]]

local callback, set_pump, playback
local started = false

local function lookup(module, name, signature)
    local proc = ffi.C.GetProcAddress(module, name)
    if proc == nil then proc = ffi.C.GetProcAddress(module, '_' .. name) end
    assert(proc ~= nil, 'private replay API missing: ' .. name)
    return ffi.cast(signature, proc)
end

local function stop()
    if callback and set_pump and set_pump(nil) ~= 0 then
        callback:free()
        callback = nil
    end
    if playback then playback:close() end
end

local function start()
    if os.getenv('SAP_BENCHMARK_MODE') ~= 'replay' then return end
    local path = os.getenv('SAP_BENCHMARK_REPLAY_SEMANTIC_TAPE')
    assert(path and path:sub(2, 2) == ':' and
        (path:sub(3, 3) == '/' or path:sub(3, 3) == string.char(92)), 'absolute journal path required')
    while not (isSampLoaded() and isSampfuncsLoaded()) do wait(0) end
    local module = ffi.C.GetModuleHandleA('! 000 SAPBench.asi')
    if module == nil then module = ffi.C.GetModuleHandleA('SanAndreasPerformance.asi') end
    assert(module ~= nil, 'private ASI required')
    local allowed = lookup(module, 'SapBenchReplayAllowed', 'int (__cdecl *)(void)')
    assert(allowed() ~= 0, 'isolated replay gate closed')
    set_pump = lookup(module, 'SapBenchSetReplayPump', 'int (__cdecl *)(SapBenchLuaReplayPump)')
    local begin_measurement = lookup(module, 'SapBenchBeginReplayMeasurement', 'int (__cdecl *)(void)')
    local end_measurement = lookup(module, 'SapBenchEndReplayMeasurement', 'int (__cdecl *)(void)')
    local inventory_begin = lookup(module, 'SapBenchBeginCaptureMeasurement', 'int (__cdecl *)(void)')
    local events = require 'samp.events'
    require 'samp.synchronization'
    local client = require 'sapbench_local_client'
    assert(type(client) == 'table' and type(client.deliver) == 'function', 'local delivery interface required')
    assert(type(client.ready) == 'function', 'local readiness interface required')
    local diagnostic = os.getenv('SAP_BENCHMARK_REPLAY_DIAGNOSTIC') == '1'
    if diagnostic then
        local report = player.inspect(path, events)
        assert(report.native_complete and report.end_reached and report.rejected_events == 0,
               'diagnostic source contains unsupported gameplay inputs')
        print(string.format('SAP benchmark diagnostic source: known=%d unknown=%d', report.known_events, report.unknown_events))
    end
    while allowed() ~= 0 and not client.ready() do wait(0) end
    assert(allowed() ~= 0 and client.ready(), 'local SA-MP world unavailable')
    playback = player.open(path, events, {
        mode = diagnostic and 'diagnostic' or 'approximate',
        allowed = function() return allowed() ~= 0 end,
        begin_measurement = function()
            if diagnostic then return true end
            if type(client.spawned) ~= 'function' or not client.spawned() then
                print('SAP benchmark semantic player: local player spawn unavailable')
                return false
            end
            inventory_begin()
            return begin_measurement() ~= 0
        end,
        end_measurement = function() return diagnostic or end_measurement() ~= 0 end,
        deliver = client.deliver,
    })
    assert(allowed() ~= 0, 'isolated replay gate closed')
    local state = playback
    callback = ffi.cast('SapBenchLuaReplayPump', function(first, last)
        local accepted = state:pump(tonumber(first), tonumber(last))
        if not accepted or tonumber(last) == 4294967295 then
            print(string.format('SAP benchmark delivery: delivered=%d consumed=%d finished=%s spawned=%s error=%s',
                state.delivered, state.consumed, tostring(state.finished), tostring(client.spawned()), tostring(state.error)))
        end
        return accepted and 1 or 0
    end)
    assert(set_pump(callback) ~= 0, 'native replay pump registration failed')
    while allowed() ~= 0 and not playback.error and not playback.finished do wait(0) end
    print(string.format('SAP benchmark %s: delivered=%d consumed=%d finished=%s ready=%s spawned=%s',
        diagnostic and 'diagnostic replay' or 'semantic replay', playback.delivered, playback.consumed,
        tostring(playback.finished), tostring(client.ready()), tostring(client.spawned())))
    if playback.error then print('SAP benchmark semantic player: ' .. playback.error) end
end

function main()
    -- Native spawn processing can reenter MoonLoader's script main. Keep
    -- the original journal cursor and its native pump for the whole run.
    if started then return end
    started = true
    local ok, err = pcall(start)
    stop()
    if not ok then print('SAP benchmark semantic player: ' .. tostring(err)) end
end

function onScriptTerminate(script)
    if script == thisScript() then stop() end
end
