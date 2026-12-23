local directory = arg[1]
package.path = directory .. '/?.lua;' .. package.path
function script_name() end
function isSampLoaded() return true end
function isSampfuncsLoaded() return true end
function isSampAvailable() return true end

local native_ready, local_spawned, time, sequence, capture_started
local records, callbacks, footer, events
local observer, frees, on_wait
os.getenv = function(key)
    if key == 'SAP_BENCHMARK_SEMANTIC_TAPE' then return 'C:/tests/events.sapevent' end
    if key == 'SAP_BENCHMARK_SECONDS' then return '1' end
end
function sampIsLocalPlayerSpawned() return local_spawned end
function wait()
    time = time + 1000
    if on_wait then
        local action = on_wait
        on_wait = nil
        action()
    end
end
function addEventHandler(name, callback)
    callbacks[name] = callback
end

local exports = {
    SapBenchStamp = function(pointer)
        sequence = sequence + 1
        pointer[0] = {sequence = sequence, gameFrame = sequence, ticks = sequence}
        return 1
    end,
    SapBenchFinishNativeCapture = function() return 1 end,
    SapBenchBeginCaptureMeasurement = function() capture_started = capture_started + 1; return 1 end,
}
package.loaded.ffi = {
    cdef = function() end,
    cast = function(signature, value)
        if signature == 'SapBenchGameplayInitObserver' then
            return setmetatable({free = function() assert(observer == nil); frees = frees + 1 end}, {
                __call = function(_, ...) return value(...) end,
            })
        end
        return value
    end,
    new = function() return {[0] = {}} end,
    C = {
        GetModuleHandleA = function() if native_ready then return 1 end end,
        GetProcAddress = function(_, name) return exports[name] end,
        GetTickCount64 = function() return time end,
    },
}
package.loaded.sapbench_tape = {
    writer = function()
        return {
            append = function(_, record) records[#records + 1] = record end,
            finish = function(_, status) footer = status end,
            abort = function() error('unexpected abort') end,
        }
    end,
}
package.loaded['samp.raknet'] = {RPC = {INITGAME = 139}, PACKET = {}}
package.loaded['samp.synchronization'] = {}
local function setup()
    native_ready, local_spawned, time, sequence, capture_started = false, false, 0, 0, 0
    observer, frees, on_wait = nil, 0, nil
    exports.SapBenchSetGameplayInitObserver = nil
    records, callbacks, footer = {}, {}, nil
    events = {
        MODULEINFO = {version = 4},
        INTERFACE = {INCOMING_RPCS = {[139] = {'onInitGame'}}, INCOMING_PACKETS = {}},
    }
    package.loaded['samp.events'] = events
    dofile(directory .. '/sapbench_record.lua')
    assert(type(events.onInitGame) == 'function' and type(callbacks.onReceiveRpc) == 'function')
    assert(#records == 0) -- Registration did not wait for or invent native stamps.
end

setup()
callbacks.onReceiveRpc(139)
events.onInitGame(1, 'hostname')
native_ready, local_spawned = true, true
main()
assert(footer and not footer.complete and not footer.initialization_seen and footer.initialization_missed)
assert(footer.initialization_identifiers_seen == 1 and footer.initialization_decoded_seen == 1)
assert(footer.measured_gameplay and capture_started == 1)
assert(records[1].kind == 'attach' and records[2].kind == 'measure_begin' and records[3].kind == 'measure_end')

setup()
native_ready = true
callbacks.onReceiveRpc(139)
local_spawned = true
main()
assert(footer and not footer.complete and footer.initialization_missed)
assert(footer.initialization_identifiers_seen == 1 and footer.initialization_decoded_seen == 0)
assert(footer.measured_gameplay and capture_started == 1)

setup()
native_ready = true
callbacks.onReceiveRpc(139)
events.onInitGame(1, 'hostname')
local_spawned = true
main()
assert(footer and footer.complete and footer.initialization_seen and not footer.initialization_missed)
assert(footer.initialization_identifiers_seen == 1 and footer.initialization_decoded_seen == 1)
assert(records[1].kind == 'attach' and records[2].kind == 'event')
assert(records[1].stamp.sequence < records[2].stamp.sequence)
assert(records[3].kind == 'measure_begin' and records[4].kind == 'measure_end')

setup()
native_ready = true
exports.SapBenchSetGameplayInitObserver = function(callback)
    observer = callback
    return 1
end
on_wait = function()
    assert(observer)
    local models = {}
    for i = 0, 211 do models[i] = i % 2 end
    local init = setmetatable({playerId = 7, vehicleModels = models}, {
        __index = function() return 0 end,
    })
    observer({[0] = init})
    callbacks.onReceiveRpc(139)
    events.onInitGame(7, 'hostname') -- Same initialization: no extra stamp.
    local_spawned = true
end
main()
assert(footer.complete and footer.initialization_source == 'native_gameplay_observer')
assert(footer.initialization_observer_seen == 1 and footer.initialization_observer_captured == 1)
assert(footer.initialization_decoded_seen == 1 and footer.initialization_identifiers_seen == 1)
assert(records[2].name == 'onInitGame' and records[2].provenance == 'native_gameplay_observer')
assert(records[2].args[2] == 'Offline replay' and records[2].args[4][211] == 1)
assert(sequence == 4 and records[3].kind == 'measure_begin' and records[4].kind == 'measure_end')
assert(observer == nil and frees == 1)
print('semantic recorder startup-order tests passed')
