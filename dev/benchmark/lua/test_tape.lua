local directory, output, samp_lib = arg[1], arg[2], arg[3]
package.path = directory .. '/?.lua;' .. package.path
if samp_lib then package.path = samp_lib .. '/?.lua;' .. package.path end
local tape = require 'sapbench_tape'
local adapter = require 'sapbench_events'

local vector = {x = 1.25, y = -2, z = 3, get = function() end}
local args = adapter.arguments('onSetPlayerPos', vector, nil, 'text\0with\0bytes', false)
local roundtrip = tape.decode(tape.encode(args))
assert(roundtrip.n == 4 and roundtrip[1].x == 1.25 and roundtrip[2] == nil)
assert(roundtrip[3] == 'text\0with\0bytes' and roundtrip[4] == false)
assert(tape.decode(tape.encode({[0] = 4, [212] = 5}))[0] == 4)
assert(not pcall(tape.decode, 's\1'))
assert(not pcall(tape.encode, math.huge))

if samp_lib then
    -- Load the target installation's actual library definitions without a
    -- game, socket, or network transport. Only the callback registry is tested.
    function isSampLoaded() return true end
    function isSampfuncsLoaded() return true end
    function getMoonloaderVersion() return 26 end
    function addEventHandler() end
    local events = require 'samp.events'
    require 'samp.synchronization'
    local captured
    local _, names, exclusions = adapter.attach(events, function(event) captured = event end,
        function(name, error) error(name .. ': ' .. error) end,
        function() return {sequence = 2, frame = 10, ticks = 1} end)
    assert(#names > 100 and #exclusions > 0)
    local vec = require 'vector3d'
    events.onSetPlayerPos(vec(1, 2, 3))
    assert(captured.args[1].x == 1 and captured.args[1].z == 3)
    local ffi = require 'ffi'
    local aim = ffi.new('AimSyncData')
    aim.aimZ = 1.5
    events.onAimSync(7, aim)
    local materialized = adapter.materialize('onAimSync', tape.decode(tape.encode(captured.args)))
    assert(materialized[1] == 7 and materialized[2].aimZ == 1.5)
    -- The installed custom marker codec takes the decoded marker list
    -- directly. Validate its call shape with a sink that retains no data.
    events.onMarkersSync({{playerId = 7, active = false}})
    local marker_writes = 0
    function raknetBitStreamWriteInt32(_, value)
        assert(type(value) == 'number')
        marker_writes = marker_writes + 1
    end
    function raknetBitStreamWriteInt16(_, value)
        assert(type(value) == 'number')
        marker_writes = marker_writes + 1
    end
    function raknetBitStreamWriteBool(_, value)
        assert(type(value) == 'boolean')
        marker_writes = marker_writes + 1
    end
    adapter.prepare(events, captured)({})
    assert(marker_writes == 3)
    print(#names .. ' decoded gameplay callbacks bound to the target schema')
end

local writer = tape.writer(output, {duration_seconds = 1})
writer:append({kind = 'attach', stamp = {sequence = 1, frame = 10, ticks = 0}})
writer:append({kind = 'event', name = 'onInitGame', stamp = {sequence = 2, frame = 10, ticks = 1},
               args = {n = 0}})
writer:append({kind = 'measure_begin', stamp = {sequence = 3, frame = 10, ticks = 2}})
writer:append({kind = 'measure_end', stamp = {sequence = 6, frame = 10, ticks = 1002}})
writer:finish({complete = true, initialization_seen = true, native_complete = true,
               errors = 0, unclassified_incoming = {rpc = {}, packet = {}}})
local reader = tape.reader(output)
assert(reader:next().kind == 'header')
assert(reader:next().kind == 'attach')
reader:close()
