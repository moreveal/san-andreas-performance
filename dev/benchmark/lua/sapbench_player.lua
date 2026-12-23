-- Private semantic journal validator and ordered offline delivery scheduler.
local tape = require 'sapbench_tape'
local adapter = require 'sapbench_events'
local player = {}
local UINT_MAX = 4294967295

local function integer(value, minimum, maximum)
    return type(value) == 'number' and value >= minimum and value <= maximum
        and value == math.floor(value)
end

local function next_record(reader)
    local before = reader.records
    local record = reader:next()
    if record == nil and reader.records == before then return nil end
    assert(type(record) == 'table', 'invalid journal record')
    return record
end

local function validate_header(record, events)
    assert(record and record.kind == 'header' and record.schema == 1, 'unsupported journal schema')
    local metadata = record.metadata
    assert(type(metadata) == 'table' and metadata.event_schema == events.MODULEINFO.version,
           'installed event schema mismatch')
    assert(integer(metadata.duration_seconds, 1, 600), 'invalid measurement duration')
    assert(type(metadata.decoded_events) == 'table', 'missing journal event names')
    local names = {}
    for _, name in ipairs(metadata.decoded_events) do
        assert(type(name) == 'string' and not names[name], 'invalid journal event names')
        names[name] = true
    end
    return names
end

local function validate_end(record, records, mode)
    local status = record.status
    assert(record.records == records - 1 and type(status) == 'table', 'invalid journal footer')
    assert(status.native_complete == true, 'native input capture incomplete')
    if mode == 'strict' then
        assert(status.complete == true and status.initialization_seen == true and status.measured_gameplay == true and status.errors == 0,
            'journal capture incomplete')
    elseif mode == 'approximate' then
        assert((status.complete == true or status.diagnostic_complete == true) and status.measured_gameplay == true,
            'measured gameplay capture incomplete')
    end
    local unknown = status.unclassified_incoming
    assert(type(unknown) == 'table' and type(unknown.rpc) == 'table' and type(unknown.packet) == 'table',
        'missing incoming coverage counts')
    if mode == 'strict' then
        assert(not next(unknown.rpc) and not next(unknown.packet), 'unclassified incoming events')
    end
end

-- Inspect a completed diagnostic journal without delivering its contents or
-- changing the game's state. Missing initialization/measure markers remain
-- explicit coverage gaps; no event values or unknown payloads are exported.
function player.inspect(path, events)
    local reader = tape.reader(path)
    local result = {known_events = 0, rejected_events = 0, unknown_events = 0,
                    initialization_seen = false, measure_begin = false, measure_end = false,
                    delivered = 0}
    local ok, err = pcall(function()
        local names = validate_header(next_record(reader), events)
        local previous_sequence, previous_ticks, attached = 0, 0, false
        while true do
            local record = assert(next_record(reader), 'unexpected journal end')
            if record.kind == 'end' then
                local status = record.status
                assert(attached and record.records == reader.records - 1 and type(status) == 'table' and
                       not next_record(reader), 'invalid diagnostic journal footer')
                result.native_complete = status.native_complete == true
                result.capture_complete = status.complete == true
                for _, kind in ipairs({'rpc', 'packet'}) do
                    local ids = status.unclassified_incoming and status.unclassified_incoming[kind]
                    assert(type(ids) == 'table', 'missing journal coverage counts')
                    for _, count in pairs(ids) do
                        assert(integer(count, 1, UINT_MAX), 'invalid journal coverage count')
                        result.unknown_events = result.unknown_events + count
                    end
                end
                break
            end
            local stamp = record.stamp
            assert(type(stamp) == 'table' and integer(stamp.sequence, 1, UINT_MAX - 1) and
                   stamp.sequence > previous_sequence and integer(stamp.frame, 0, UINT_MAX) and
                   integer(stamp.ticks, previous_ticks, 9007199254740991), 'invalid journal stamp')
            previous_sequence, previous_ticks = stamp.sequence, stamp.ticks
            if record.kind == 'attach' then
                assert(not attached, 'unexpected attach marker')
                attached = true
            elseif record.kind == 'event' then
                assert(attached and not result.measure_end, 'event outside capture')
                if names[record.name] and integer(record.id, 0, 255) and
                   record.name ~= 'onPlayAudioStream' and pcall(adapter.prepare, events, record) then
                    result.known_events = result.known_events + 1
                    result.initialization_seen = result.initialization_seen or record.name == 'onInitGame'
                else
                    result.rejected_events = result.rejected_events + 1
                end
            elseif record.kind == 'measure_begin' then
                assert(attached and not result.measure_begin and not result.measure_end, 'unexpected measure_begin marker')
                result.measure_begin = true
            elseif record.kind == 'measure_end' then
                assert(attached and result.measure_begin and not result.measure_end, 'unexpected measure_end marker')
                result.measure_end = true
            else
                error('unknown journal record kind')
            end
        end
        result.end_reached = true
    end)
    reader:close()
    if not ok then error(err, 0) end
    return result
end

local function validator(events, names, mode)
    local previous_sequence, previous_ticks = 0, 0
    local phase, initialized = 'attach', false
    return function(record)
        local stamp = record.stamp
        assert(type(stamp) == 'table' and integer(stamp.sequence, 1, UINT_MAX - 1)
            and stamp.sequence > previous_sequence and integer(stamp.frame, 0, UINT_MAX)
            and integer(stamp.ticks, previous_ticks, 9007199254740991), 'invalid journal stamp')
        previous_sequence, previous_ticks = stamp.sequence, stamp.ticks
        local kind = record.kind
        if kind == 'attach' then
            assert(phase == 'attach', 'unexpected attach marker')
            phase = 'initializing'
        elseif kind == 'event' then
            assert(phase == 'initializing' or phase == 'measuring', 'event outside capture')
            assert(names[record.name] and integer(record.id, 0, 255), 'unknown journal event')
            -- An audio URL may trigger external I/O even in a local client.
            assert(record.name ~= 'onPlayAudioStream', 'remote audio event outside local playback')
            local encode = adapter.prepare(events, record)
            if record.name == 'onInitGame' then initialized = true end
            return encode
        elseif kind == 'measure_begin' then
            assert(phase == 'initializing' and (mode ~= 'strict' or initialized), 'unexpected measure_begin marker')
            phase = 'measuring'
        elseif kind == 'measure_end' then
            assert(phase == 'measuring', 'unexpected measure_end marker')
            phase = 'finished'
        else
            error('unknown journal record kind')
        end
    end, function() return phase == 'finished' or (mode == 'diagnostic' and phase == 'initializing') end
end

-- Validate the completed file before any playback. Keep its file handle open
-- and revalidate records as they are consumed, bounding working memory.
function player.open(path, events, host)
    assert(type(host.allowed) == 'function' and type(host.deliver) == 'function'
        and type(host.begin_measurement) == 'function' and type(host.end_measurement) == 'function',
        'missing isolated local host interface')
    local reader = tape.reader(path)
    local mode = host.mode or 'strict'
    assert(mode == 'strict' or mode == 'approximate' or mode == 'diagnostic', 'invalid playback mode')
    local validator_step, complete
    local current, encode
    local function advance()
        current = assert(next_record(reader), 'unexpected journal end')
        if current.kind == 'end' then
            validate_end(current, reader.records, mode)
            assert(complete() and not next_record(reader), 'unfinished or trailing journal records')
            current, encode = nil, nil
        else
            encode = validator_step(current)
        end
    end
    local function start()
        local names = validate_header(next_record(reader), events)
        validator_step, complete = validator(events, names, mode)
        advance()
    end
    local ok, err = pcall(function()
        start()
        while current do advance() end
        reader:rewind()
        start()
    end)
    if not ok then
        reader:close()
        error(err, 0)
    end

    local state = {finished = false, consumed = 0, delivered = 0}
    local previous_last = 0
    function state:close()
        reader:close()
    end
    function state:pump(first, last)
        if self.finished or self.error then return false end
        local accepted, failure = pcall(function()
            assert(host.allowed() == true, 'offline gate closed')
            assert(integer(first, previous_last + 1, UINT_MAX) and integer(last, first, UINT_MAX),
                   'invalid native sequence interval')
            if current then
                assert(current.stamp.sequence >= first, 'semantic/native sequence collision')
            end
            local expected = first
            local pending = {}
            while current and current.stamp.sequence <= last do
                assert(current.stamp.sequence == expected, 'missing semantic sequence')
                pending[#pending + 1] = {record = current, encode = encode}
                expected = expected + 1
                advance()
            end
            if last == UINT_MAX then
                assert(not current, 'unconsumed semantic events')
            else
                assert(expected == last + 1, 'missing semantic sequence')
            end
            for _, item in ipairs(pending) do
                assert(host.allowed() == true, 'offline gate closed')
                local kind = item.record.kind
                if kind == 'event' then
                    assert(host.deliver(item.record, item.encode) == true, 'local event rejected')
                    self.delivered = self.delivered + 1
                elseif kind == 'measure_begin' then
                    assert(host.begin_measurement() == true, 'measurement start rejected')
                elseif kind == 'measure_end' then
                    assert(host.end_measurement() == true, 'measurement finish rejected')
                end
                self.consumed = self.consumed + 1
            end
            assert(host.allowed() == true, 'offline gate closed')
            if last == UINT_MAX then
                self.finished = true
                self:close()
            end
            previous_last = last
        end)
        if not accepted then
            self.error = tostring(failure)
            self:close()
        end
        return accepted
    end
    return state
end

return player
