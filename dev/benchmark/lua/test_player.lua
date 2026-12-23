local directory, output, samp_lib = arg[1], arg[2], arg[3]
package.path = directory .. '/?.lua;' .. samp_lib .. '/?.lua;' .. package.path
function isSampLoaded() return true end
function isSampfuncsLoaded() return true end
function getMoonloaderVersion() return 26 end
function addEventHandler() end
local events = require 'samp.events'
require 'samp.synchronization'
local tape = require 'sapbench_tape'
local player = require 'sapbench_player'

local ids = {}
for id, entry in pairs(events.INTERFACE.INCOMING_RPCS) do
    if type(entry[1]) == 'string' then ids[entry[1]] = id end
end
local function stamp(sequence)
    return {sequence = sequence, ticks = sequence * 10, frame = 10}
end
local function create(path, wrong_schema, duplicate, wrong_event)
    local writer = tape.writer(path, {
        duration_seconds = 1,
        event_schema = events.MODULEINFO.version + (wrong_schema and 1 or 0),
        decoded_events = {'onInitGame', 'onSetPlayerPos'},
    })
    local models = {}
    for i = 0, 211 do models[i] = 0 end
    writer:append({kind = 'attach', stamp = stamp(2)})
    writer:append({kind = 'event', source = 'rpc', name = 'onInitGame', id = ids.onInitGame,
        stamp = stamp(3), args = {n = 5, 1, 'Offline replay', {}, models, false}})
    writer:append({kind = 'measure_begin', stamp = stamp(duplicate and 3 or 5)})
    writer:append({kind = 'event', source = 'rpc', name = 'onSetPlayerPos',
        id = wrong_event and ids.onInitGame or ids.onSetPlayerPos,
        stamp = stamp(7), args = {n = 1, {x = 1, y = 2, z = 3}}})
    writer:append({kind = 'measure_end', stamp = stamp(8)})
    writer:finish({complete = true, initialization_seen = true, measured_gameplay = true,
        native_complete = true, errors = 0, unclassified_incoming = {rpc = {}, packet = {}}})
end

local gate = true
local trace = {}
local function log(value) trace[#trace + 1] = value; return true end
-- Run the installed SAMP.Lua codec against a local in-memory fixture for
-- the typed position event. There are no game, transport or client calls.
function raknetBitStreamWriteFloat(stream, value) stream[#stream + 1] = value end
local host = {
    allowed = function() return gate end,
    begin_measurement = function() return log('begin') end,
    end_measurement = function() return log('end') end,
    deliver = function(record, encode)
        if record.name == 'onSetPlayerPos' then
            local typed = {}
            encode(typed)
            assert(typed[1] == 1 and typed[2] == 2 and typed[3] == 3)
        end
        return log(record.name)
    end,
}
create(output)
local run = player.open(output, events, host)
assert(run:pump(2, 3) and run:pump(5, 5) and run:pump(7, 4294967295))
assert(run.finished and run.consumed == 5)
assert(table.concat(trace, ',') == 'onInitGame,begin,onSetPlayerPos,end')
gate = false
run = player.open(output, events, host)
assert(not run:pump(2, 3) and #trace == 4)
gate = true
run = player.open(output, events, host)
assert(not run:pump(1, 3) and #trace == 4)
run = player.open(output, events, host)
assert(not run:pump(3, 3) and #trace == 4)
run = player.open(output, events, host)
assert(not run:pump(2, 4) and #trace == 4)
os.remove(output)
create(output, true)
assert(not pcall(player.open, output, events, host))
os.remove(output)
create(output, false, true)
assert(not pcall(player.open, output, events, host))
os.remove(output)
create(output, false, false, true)
assert(not pcall(player.open, output, events, host))
os.remove(output)
local diagnostic = tape.writer(output, {
    duration_seconds = 1, event_schema = events.MODULEINFO.version,
    decoded_events = {'onSetPlayerPos'},
})
diagnostic:append({kind = 'attach', stamp = stamp(2)})
diagnostic:append({kind = 'event', source = 'rpc', name = 'onSetPlayerPos', id = ids.onSetPlayerPos,
    stamp = stamp(3), args = {n = 1, {x = 1, y = 2, z = 3}}})
diagnostic:finish({complete = false, initialization_seen = false, measured_gameplay = false,
    native_complete = true, errors = 1, unclassified_incoming = {rpc = {[238] = 2}, packet = {}}})
local info = player.inspect(output, events)
assert(info.known_events == 1 and info.rejected_events == 0 and info.unknown_events == 2)
assert(info.end_reached and info.native_complete and info.delivered == 0 and not info.capture_complete)
assert(not info.initialization_seen and not info.measure_begin and not info.measure_end)
assert(not pcall(player.open, output, events, host))
os.remove(output)
print('semantic journal validation and local codec dry-run passed')
