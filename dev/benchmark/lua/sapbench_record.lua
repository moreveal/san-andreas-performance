-- Private recording entry point for MoonLoader. Install only in a development
-- installation with the SAP_BENCHMARK ASI and an unused local tape path.
script_name('SAP benchmark input recorder')
local ffi = require 'ffi'
local tape = require 'sapbench_tape'
local adapter = require 'sapbench_events'

ffi.cdef[[
void* __stdcall GetModuleHandleA(const char* lpModuleName);
void* __stdcall GetProcAddress(void* hModule, const char* lpProcName);
uint64_t __stdcall GetTickCount64(void);
typedef struct {
    uint32_t sequence;
    uint32_t gameFrame;
    int64_t ticks;
} SapBenchLuaStamp;
typedef struct {
    uint32_t playerId, zoneNames, useCJWalk, allowWeapons, limitGlobalChatRadius;
    float globalChatRadius;
    uint32_t stuntBonus;
    float nametagDrawDist;
    uint32_t disableEnterExits, nametagLOS, tirePopping;
    int32_t classesAvailable;
    uint32_t showPlayerTags;
    int32_t playerMarkersMode;
    uint32_t worldTime, worldWeather;
    float gravity;
    uint32_t lanMode;
    int32_t deathMoneyDrop;
    uint32_t instagib;
    int32_t normalOnfootSendrate, normalIncarSendrate, normalFiringSendrate, sendMultiplier, lagCompMode;
    uint32_t vehicleFriendlyFire;
    uint8_t vehicleModels[212];
} SapBenchGameplayInitialization;
typedef void (__cdecl *SapBenchGameplayInitObserver)(const SapBenchGameplayInitialization*);
]]

local writer, stamp_api, finish_api, begin_capture_api
local init_seen, spawned, stopped = false, false, false
local errors, messages, unknown, skipped = 0, {}, {rpc = {}, packet = {}}, {rpc = {}, packet = {}}
local diagnostic_errors, known_events_captured = 0, 0
local measurement_started, measurement_ended = false, false
local started_at
local output, duration, events, known, names, exclusions
local initialization_id, initialization_observed, initialization_decoded = nil, 0, 0
local initialization_missed = false
local initialization_source
local observer_api, observer_callback, observer_registered, observer_inflight
local observer_registered_ever, observer_seen, observer_captured = false, 0, 0
local native_duplicate_pending = false
local register_observer, unregister_observer

local function absolute(path)
    return type(path) == 'string' and path:match('^[A-Za-z]:[/\\]') ~= nil and
           not path:find('%z')
end

local function trim(value)
    return value:match('^%s*(.-)%s*$')
end

local function sidecar_config()
    if type(getGameDirectory) ~= 'function' then return end
    local directory = getGameDirectory()
    if not absolute(directory) then return end
    local file = io.open(directory .. '/SAPBenchRecord.ini', 'rb')
    if not file then return end
    local data = file:read(8193) or ''
    file:close()
    assert(#data <= 8192 and not data:find('%z'), 'invalid recording sidecar size or encoding')
    if data:sub(1, 3) == '\239\187\191' then data = data:sub(4) end
    local values, recording = {}, false
    for line in (data .. '\n'):gmatch('(.-)\n') do
        line = trim(line)
        if line ~= '' and line:sub(1, 1) ~= ';' and line:sub(1, 1) ~= '#' then
            local section = line:match('^%[([^%]]+)%]$')
            if section then
                recording = trim(section):lower() == 'recording'
            elseif recording then
                local key, value = line:match('^([^=]+)=(.*)$')
                assert(key, 'invalid recording sidecar entry')
                key, value = trim(key):lower(), trim(value)
                assert(key ~= '' and values[key] == nil, 'duplicate or invalid recording sidecar key')
                values[key] = value
            end
        end
    end
    assert(absolute(values.semantictape), 'absolute SemanticTape path required')
    return values.semantictape, values.seconds
end

local function recording_config()
    local output = os.getenv('SAP_BENCHMARK_SEMANTIC_TAPE')
    local seconds = os.getenv('SAP_BENCHMARK_SECONDS')
    if output == nil then
        local ok, path, duration = pcall(sidecar_config)
        if not ok then
            print('SAP benchmark recorder: invalid recording sidecar')
            return
        end
        output, seconds = path, duration
    end
    if not absolute(output) then return end
    local duration = tonumber(seconds) or 600
    if duration < 1 or duration > 600 or duration ~= math.floor(duration) then duration = 600 end
    return output, duration
end

local function lookup(module, name, signature)
    local proc = ffi.C.GetProcAddress(module, name)
    if proc == nil then proc = ffi.C.GetProcAddress(module, '_' .. name) end
    if proc == nil then return nil end
    return ffi.cast(signature, proc)
end

local function stamp()
    if not stamp_api then return nil end
    local value = ffi.new('SapBenchLuaStamp[1]')
    if stamp_api(value) == 0 then return nil end
    return {sequence = tonumber(value[0].sequence), frame = tonumber(value[0].gameFrame),
            ticks = tonumber(value[0].ticks)}
end

local function failure(name, detail)
    errors = errors + 1
    if name ~= 'late_attach' then diagnostic_errors = diagnostic_errors + 1 end
    -- Keep only bounded diagnostics; callback arguments stay on the tape.
    if #messages < 16 then messages[#messages + 1] = {event = name, error = tostring(detail):sub(1, 200)} end
end

local function append(record)
    if not writer or stopped then return false end
    local ok, err = pcall(writer.append, writer, record)
    if not ok then
        failure('tape_write', err)
        writer:abort()
        writer = nil
        stopped = true
        unregister_observer()
        if finish_api then finish_api() end
        return false
    end
    if record.kind == 'event' then known_events_captured = known_events_captured + 1 end
    return true
end

local function finish(complete)
    if stopped then return end
    if spawned then
        local ending = stamp()
        if ending then
            measurement_ended = append({kind = 'measure_end', stamp = ending})
        else
            failure('measure_end', 'native frame stamp unavailable')
        end
    end
    if stopped then return end
    stopped = true
    unregister_observer()
    local native_complete = finish_api and finish_api() ~= 0 or false
    local unknown_count = 0
    for _, ids in pairs(unknown) do
        for _, count in pairs(ids) do unknown_count = unknown_count + count end
    end
    if writer then
        local ok, err = pcall(writer.finish, writer, {
            complete = complete and init_seen and spawned and native_complete and errors == 0 and unknown_count == 0,
            diagnostic_complete = complete and spawned and native_complete and measurement_started and
                                  measurement_ended and diagnostic_errors == 0 and known_events_captured > 0,
            diagnostic_errors = diagnostic_errors,
            known_events_captured = known_events_captured,
            initialization_seen = init_seen,
            initialization_identifiers_seen = initialization_observed,
            initialization_decoded_seen = initialization_decoded,
            initialization_missed = initialization_missed,
            initialization_source = initialization_source,
            initialization_observer_available = observer_api ~= nil,
            initialization_observer_registered = observer_registered_ever,
            initialization_observer_seen = observer_seen,
            initialization_observer_captured = observer_captured,
            measured_gameplay = spawned,
            native_complete = native_complete,
            errors = errors,
            messages = messages,
            unclassified_incoming = unknown,
            excluded_incoming = skipped,
            -- A semantic tape alone cannot qualify complete engine replay.
            replay_validated = false,
        })
        if not ok then
            writer:abort()
            print('SAP benchmark recorder could not finish: ' .. tostring(err))
        else
            print('SAP benchmark recorder: capture finished')
        end
        writer = nil
    end
end

local function prepare_writer()
    if writer then
        register_observer()
        return true
    end
    if stopped or not events then return false end
    local module = ffi.C.GetModuleHandleA('SanAndreasPerformance.asi')
    if module == nil then module = ffi.C.GetModuleHandleA('! 000 SAPBench.asi') end
    if module == nil then return false end
    stamp_api = lookup(module, 'SapBenchStamp', 'int (__cdecl *)(SapBenchLuaStamp*)')
    finish_api = lookup(module, 'SapBenchFinishNativeCapture', 'int (__cdecl *)(void)')
    begin_capture_api = lookup(module, 'SapBenchBeginCaptureMeasurement', 'int (__cdecl *)(void)')
    observer_api = lookup(module, 'SapBenchSetGameplayInitObserver',
                          'int (__cdecl *)(SapBenchGameplayInitObserver)')
    if not stamp_api or not finish_api then return false end
    local attached = stamp_api and stamp()
    if not attached then return false end
    local opened, result = pcall(tape.writer, output, {
        event_schema = events.MODULEINFO.version,
        duration_seconds = duration,
        decoded_events = names,
        excluded_events = exclusions,
    })
    if not opened then
        print('SAP benchmark recorder: semantic journal destination unavailable')
        stopped = true
        finish_api()
        return false
    end
    writer = result
    append({kind = 'attach', stamp = attached})
    if writer then register_observer() end
    return writer ~= nil
end

local function event_stamp()
    return prepare_writer() and stamp() or nil
end

local boolean_fields = {
    'zoneNames', 'useCJWalk', 'allowWeapons', 'limitGlobalChatRadius', 'stuntBonus',
    'disableEnterExits', 'nametagLOS', 'tirePopping', 'showPlayerTags', 'lanMode',
    'instagib', 'vehicleFriendlyFire',
}
local numeric_fields = {
    'globalChatRadius', 'nametagDrawDist', 'classesAvailable', 'playerMarkersMode',
    'worldTime', 'worldWeather', 'gravity', 'deathMoneyDrop', 'normalOnfootSendrate',
    'normalIncarSendrate', 'normalFiringSendrate', 'sendMultiplier', 'lagCompMode',
}

local function observer_arguments(pointer)
    assert(pointer ~= nil, 'native initialization observer supplied no state')
    local value = pointer[0]
    local settings, models = {}, {}
    for _, key in ipairs(boolean_fields) do
        local flag = tonumber(value[key])
        assert(flag == 0 or flag == 1, 'invalid initialization flag')
        settings[key] = flag == 1
    end
    for _, key in ipairs(numeric_fields) do
        local number = tonumber(value[key])
        assert(number and number == number and number ~= math.huge and number ~= -math.huge,
               'invalid initialization number')
        settings[key] = number
    end
    for i = 0, 211 do
        local model = tonumber(value.vehicleModels[i])
        assert(model and model >= 0 and model <= 255 and model == math.floor(model),
               'invalid initialization model')
        models[i] = model
    end
    local id = tonumber(value.playerId)
    assert(id and id >= 0 and id <= 65535 and id == math.floor(id), 'invalid initialization player id')
    return {n = 5, id, 'Offline replay', settings, models, settings.vehicleFriendlyFire}
end

register_observer = function()
    if stopped or observer_registered or not observer_api then return end
    if not observer_callback then
        observer_callback = ffi.cast('SapBenchGameplayInitObserver', function(pointer)
            observer_inflight = true
            local ok, err = pcall(function()
                if stopped then return end
                observer_seen = observer_seen + 1
                if init_seen then
                    if observer_seen > 1 then
                        failure('native_initialization_observer', 'multiple native gameplay initializations')
                    end
                    return
                end
                local args = observer_arguments(pointer)
                local observed_stamp = stamp()
                assert(observed_stamp and writer and type(initialization_id) == 'number',
                       'native initialization stamp unavailable')
                if append({kind = 'event', source = 'rpc', id = initialization_id,
                           name = 'onInitGame', stamp = observed_stamp, args = args,
                           provenance = 'native_gameplay_observer'}) then
                    init_seen = true
                    initialization_source = 'native_gameplay_observer'
                    native_duplicate_pending = true
                    observer_captured = observer_captured + 1
                end
            end)
            observer_inflight = false
            if not ok then failure('native_initialization_observer', err) end
        end)
    end
    if observer_api(observer_callback) ~= 0 then
        observer_registered = true
        observer_registered_ever = true
    end
end

unregister_observer = function()
    if observer_inflight or not observer_callback then return end
    if not observer_registered or observer_api(nil) ~= 0 then
        observer_callback:free()
        observer_callback = nil
        observer_registered = false
    end
end

local function ready(predicate)
    if type(predicate) ~= 'function' then return false end
    local ok, value = pcall(predicate)
    return ok and value == true
end

local function attach_events()
    if events then return true end
    if not output then output, duration = recording_config() end
    if not output or not ready(isSampLoaded) or not ready(isSampfuncsLoaded) or
       type(addEventHandler) ~= 'function' then return false end
    -- Install decoded callbacks as soon as the supported library is ready,
    -- independently of the native stamp recorder. Events without a real
    -- sequence are counted as failures and their values are never queued.
    initialization_id = require('samp.raknet').RPC.INITGAME
    local function observe(kind, id)
        if stopped then return end
        if kind == 'rpc' and id == initialization_id then
            initialization_observed = initialization_observed + 1
        end
        if not known then return end
        local classification = known[kind][id]
        if classification ~= 'captured' then
            local counts = classification == 'excluded' and skipped[kind] or unknown[kind]
            counts[id] = (counts[id] or 0) + 1
        end
    end
    -- Install identifier-only observation before installing the codec's
    -- callbacks, to distinguish a missing standard initialization RPC
    -- from an identifier that arrived but was never decoded.
    addEventHandler('onReceiveRpc', function(id) observe('rpc', id) end)
    addEventHandler('onReceivePacket', function(id) observe('packet', id) end)
    events = require 'samp.events'
    require 'samp.synchronization'
    known, names, exclusions = adapter.attach(events, function(record)
        if record.name == 'onInitGame' then record.provenance = 'samp_lua' end
        if append(record) and record.name == 'onInitGame' then
            init_seen = true
            initialization_source = 'samp_lua'
        end
    end, failure, event_stamp, function(name)
        if name == 'onInitGame' then initialization_decoded = initialization_decoded + 1 end
    end)
    local standard_init = events.onInitGame
    events.onInitGame = function(...)
        -- The native entry may be observed before SAMP.Lua's callback.
        -- Suppress the duplicate before it can consume a native stamp.
        if native_duplicate_pending then
            native_duplicate_pending = false
            initialization_decoded = initialization_decoded + 1
            return
        end
        return standard_init(...)
    end
    print('SAP benchmark recorder: decoded event callbacks attached')
    return true
end

local function spawned_now()
    return (type(isSampAvailable) ~= 'function' or ready(isSampAvailable)) and
           ready(sampIsLocalPlayerSpawned)
end

function onSystemInitialized()
    attach_events()
end

function main()
    if not output then output, duration = recording_config() end
    if not output then return end
    while not attach_events() do wait(0) end
    while not stopped do
        prepare_writer()
        if not spawned and spawned_now() then
            if not init_seen then
                initialization_missed = true
                failure('late_attach', 'local player spawned before initialization capture')
                print('SAP benchmark recorder: initialization was missed; preserving diagnostic gameplay capture')
            end
            spawned = true
            started_at = tonumber(ffi.C.GetTickCount64())
            if not begin_capture_api or begin_capture_api() == 0 then
                print('SAP benchmark recorder: native measurement start unavailable')
            end
            local beginning = writer and stamp()
            if beginning then
                measurement_started = append({kind = 'measure_begin', stamp = beginning})
            else
                failure('measure_begin', 'native frame stamp unavailable')
            end
        end
        if started_at and tonumber(ffi.C.GetTickCount64()) - started_at >= duration * 1000 then
            finish(true)
        end
        if not stopped then wait(0) end
    end
    unregister_observer()
end

function onScriptTerminate(script)
    if script == thisScript() then
        if writer then finish(false) end
        unregister_observer()
    end
end

-- MoonLoader may load the script before main/onSystemInitialized; take
-- that opportunity if the declared dependencies are already available.
attach_events()
