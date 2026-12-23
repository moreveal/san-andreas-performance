-- Adapter for MoonLoader's existing SAMP.Lua decoded gameplay events.
local ffi = require 'ffi'
local adapter = {}

-- Transport, authentication, and client security checks are outside the
-- offline gameplay journal. Only event names/counts are kept for these.
local excluded = {
    onAuthenticationRequest = true,
    onConnectionRequestAccepted = true,
    onConnectionRejected = true,
    onConnectionLost = true,
    onConnectionBanned = true,
    onConnectionAttemptFailed = true,
    onConnectionNoFreeSlot = true,
    onConnectionPasswordInvalid = true,
    onConnectionClosed = true,
    onClientCheck = true,
    onServerStatisticsResponse = true,
    -- A URL could initiate external I/O during local replay. Its payload
    -- is outside the private gameplay journal.
    onPlayAudioStream = true,
}

-- SAMP.Lua decodes these into fixed-size value structs without pointers.
local sync_types = {
    onAimSync = 'AimSyncData',
    onBulletSync = 'BulletSyncData',
    onUnoccupiedSync = 'UnoccupiedSyncData',
    onTrailerSync = 'TrailerSyncData',
    onPassengerSync = 'PassengerSyncData',
}

local function approved(name)
    return type(name) == 'string' and name:sub(1, 2) == 'on' and not excluded[name]
end

local function normalize(value, depth)
    assert(depth < 32, 'nested event limit')
    local kind = type(value)
    if kind == 'nil' or kind == 'number' or kind == 'string' or kind == 'boolean' then
        return value
    end
    if kind == 'table' then
        if type(rawget(value, 'get')) == 'function' and type(value.x) == 'number' and
           type(value.y) == 'number' and type(value.z) == 'number' then
            return {x = value.x, y = value.y, z = value.z}
        end
        local copy = {}
        for key, item in pairs(value) do
            assert(type(key) == 'string' or type(key) == 'number', 'unsupported event key')
            copy[key] = normalize(item, depth + 1)
        end
        return copy
    end
    -- MoonLoader can expose its vector values as userdata/cdata depending
    -- on the build. Extract precisely three coordinates, never a pointer.
    local ok, x, y, z = pcall(function() return value.x, value.y, value.z end)
    if ok and type(x) == 'number' and type(y) == 'number' and type(z) == 'number' then
        return {x = x, y = y, z = z}
    end
    error('unsupported decoded value: ' .. kind)
end

function adapter.arguments(name, ...)
    local values = {n = select('#', ...)}
    for i = 1, values.n do
        local value = select(i, ...)
        local sync = i == 2 and sync_types[name]
        if sync then
            assert(ffi.istype(sync, value), 'unexpected sync value type')
            values[i] = {sync_type = sync, bytes = ffi.string(ffi.cast('const char*', value), ffi.sizeof(sync))}
        elseif name == 'onInitGame' and i == 2 then
            -- The server identity is immaterial to simulation initialization.
            values[i] = 'Offline replay'
        else
            values[i] = normalize(value, 0)
        end
    end
    return values
end

function adapter.materialize(name, values)
    assert(approved(name), 'event outside gameplay schema')
    assert(type(values) == 'table' and type(values.n) == 'number' and values.n >= 0 and
           values.n <= 256 and values.n == math.floor(values.n), 'invalid event arguments')
    local args = {}
    for key in pairs(values) do
        assert(key == 'n' or (type(key) == 'number' and key == math.floor(key) and
               key >= 1 and key <= values.n), 'unexpected event argument key')
    end
    for i = 1, values.n do
        local value = values[i]
        local sync = i == 2 and sync_types[name]
        if sync then
            assert(type(value) == 'table' and value.sync_type == sync and type(value.bytes) == 'string' and
                   #value.bytes == ffi.sizeof(sync), 'invalid sync data')
            local decoded = ffi.new(sync)
            ffi.copy(decoded, value.bytes, #value.bytes)
            args[i] = decoded
        else
            args[i] = value
        end
    end
    return args, values.n
end

local custom_argument_counts = {
    onInitGame = 5, onCreateObject = 2, onInitMenu = 8, onVehicleStreamIn = 2,
    onUpdateScoresAndPings = 1, onSetObjectMaterial = 2, onSetObjectMaterialText = 2,
    onPlayerSync = 2, onVehicleSync = 3, onMarkersSync = 1,
}

local function validate_field(io, definition, value)
    if type(definition) == 'table' then
        assert(type(value) == 'table', 'nested event argument missing')
        for _, field in ipairs(definition) do
            local key, field_type = next(field)
            validate_field(io, field_type, value[key])
        end
        return
    end
    local serializer = assert(io[definition], 'unsupported event field type')
    assert(type(serializer.write) == 'function', 'event field writer missing')
    assert(value ~= nil, 'event field missing')
    if definition:match('^bool') then
        assert(type(value) == 'boolean', 'invalid boolean field')
    elseif definition:lower():find('string', 1, true) then
        assert(type(value) == 'string', 'invalid string field')
    elseif definition:match('^u?int') or definition == 'float' then
        assert(type(value) == 'number', 'invalid numeric field')
    elseif definition == 'vector2d' or definition == 'vector3d' then
        assert(type(value) == 'table' and type(value.x) == 'number' and
               type(value.y) == 'number' and (definition == 'vector2d' or type(value.z) == 'number'),
               'invalid vector field')
    end
end

local function write_value(io, stream, definition, value)
    if type(definition) == 'table' then
        assert(type(value) == 'table', 'nested event argument missing')
        for _, field in ipairs(definition) do
            local key, field_type = next(field)
            write_value(io, stream, field_type, value[key])
        end
        return
    end
    local serializer = assert(io[definition], 'unsupported event field type')
    assert(type(serializer.write) == 'function', 'event field writer missing')
    serializer.write(stream, value)
end

-- Construct an event using the target's installed schema. The caller owns
-- the local offline delivery mechanism; this function has no send path.
function adapter.prepare(events, record)
    assert(record.kind == 'event' and approved(record.name), 'event is not part of offline gameplay')
    local interface = events.INTERFACE
    local entries = record.source == 'rpc' and interface.INCOMING_RPCS or
                    record.source == 'packet' and interface.INCOMING_PACKETS
    local entry = assert(entries and entries[record.id], 'event schema missing')
    local names = type(entry[1]) == 'table' and entry[1] or {entry[1]}
    local matches = false
    for _, name in ipairs(names) do matches = matches or name == record.name end
    assert(matches, 'recorded event name does not match local schema')
    local args, count = adapter.materialize(record.name, record.args)
    if type(entry[2]) == 'function' then
        assert(type(entry[3]) == 'function' and count == custom_argument_counts[record.name],
               'unsupported custom event schema')
    else
        assert(count == #entry - 1, 'event argument count mismatch')
        for i = 2, #entry do
            local _, definition = next(entry[i])
            validate_field(interface.BitStreamIO, definition, args[i - 1])
        end
    end
    if record.name == 'onInitGame' then
        -- The installed SAMP.Lua reader stores a zero-indexed vehicle table,
        -- while its writer consumes that same table starting at index one.
        local models = {}
        assert(type(args[4]) == 'table', 'vehicle model table missing')
        for i = 0, 211 do
            assert(type(args[4][i]) == 'number', 'vehicle model missing')
            models[i + 1] = args[4][i]
        end
        args[4] = models
    end
    if record.name == 'onMarkersSync' then
        assert(type(args[1]) == 'table', 'marker list missing')
    end
    return function(stream)
        if type(entry[2]) == 'function' then
            -- The installed markers reader returns {markers}, whereas its
            -- writer takes the marker list itself rather than callback args.
            entry[3](stream, record.name == 'onMarkersSync' and args[1] or args)
            return
        end
        for i = 2, #entry do
            local _, definition = next(entry[i])
            write_value(interface.BitStreamIO, stream, definition, args[i - 1])
        end
    end
end

-- Connect one callback for every event supplied by SAMP.Lua, without
-- replacing or changing the contents of any client events.
function adapter.attach(events, record, fail, stamp, decoded)
    local known = {rpc = {}, packet = {}}
    local names, exclusions = {}, {}
    local seen = {}
    local tables = {rpc = events.INTERFACE.INCOMING_RPCS, packet = events.INTERFACE.INCOMING_PACKETS}
    for kind, entries in pairs(tables) do
        for id, entry in pairs(entries) do
            local callbacks = type(entry[1]) == 'table' and entry[1] or {entry[1]}
            local covered = true
            local unsupported = false
            for _, callback in ipairs(callbacks) do
                if approved(callback) then
                    assert(not seen[callback], 'ambiguous event name: ' .. callback)
                    seen[callback] = true
                    names[#names + 1] = callback
                    -- Bind per iteration; callbacks run long after setup.
                    local event_kind, event_id, name = kind, id, callback
                    events[name] = function(...)
                        if decoded then decoded(name) end
                        local ok, arguments = pcall(adapter.arguments, name, ...)
                        if not ok then
                            fail(name, arguments)
                            return
                        end
                        local event_stamp = stamp()
                        if not event_stamp then
                            fail(name, 'native frame stamp unavailable')
                            return
                        end
                        record({kind = 'event', source = event_kind, id = event_id, name = name,
                                stamp = event_stamp, args = arguments})
                        -- A nil return lets the existing client and all mods
                        -- continue processing the original decoded event.
                    end
                else
                    exclusions[#exclusions + 1] = callback
                    covered = false
                    unsupported = unsupported or callback == 'onPlayAudioStream'
                end
            end
            known[kind][id] = covered and 'captured' or unsupported and 'unsupported' or 'excluded'
        end
    end
    -- Explicit protocol-control identifiers from the installed codec.
    -- Count these only. RPC/TIMESTAMP envelopes and all unrecognised
    -- identifiers retain their fail-closed unclassified status.
    local control_packets = {
        'INTERNAL_PING', 'PING', 'PING_OPEN_CONNECTIONS', 'CONNECTED_PONG',
        'BROADCAST_PINGS', 'DETECT_LOST_CONNECTIONS', 'PONG',
        'REQUEST_STATIC_DATA', 'CONNECTION_REQUEST', 'AUTHENTICATION',
        'SECURED_CONNECTION_RESPONSE', 'SECURED_CONNECTION_CONFIRMATION',
        'OPEN_CONNECTION_REQUEST', 'OPEN_CONNECTION_REPLY', 'CONNECTION_COOKIE',
        'RSA_PUBLIC_KEY_MISMATCH', 'CONNECTION_ATTEMPT_FAILED',
        'NEW_INCOMING_CONNECTION', 'NO_FREE_INCOMING_CONNECTIONS',
        'DISCONNECTION_NOTIFICATION', 'CONNECTION_LOST', 'CONNECTION_REQUEST_ACCEPTED',
        'INITIALIZE_ENCRYPTION', 'CONNECTION_BANNED', 'INVALID_PASSWORD',
        'MODIFIED_PACKET', 'REMOTE_DISCONNECTION_NOTIFICATION', 'REMOTE_CONNECTION_LOST',
        'REMOTE_NEW_INCOMING_CONNECTION', 'REMOTE_EXISTING_CONNECTION',
        'ADVERTISE_SYSTEM',
    }
    local packet_ids = require('samp.raknet').PACKET
    for _, name in ipairs(control_packets) do
        local id = packet_ids[name]
        if type(id) == 'number' and not known.packet[id] then known.packet[id] = 'excluded' end
    end
    table.sort(names)
    table.sort(exclusions)
    return known, names, exclusions
end

return adapter
