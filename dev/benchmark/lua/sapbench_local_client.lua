-- Local-only semantic delivery for the private replay runtime.
-- Never send network messages or emulate authentication/connection events.
local ffi = require 'ffi'
ffi.cdef[[
void* __stdcall GetModuleHandleA(const char* lpModuleName);
void* __stdcall GetProcAddress(void* hModule, const char* lpProcName);
]]

local client = {}
local module = ffi.C.GetModuleHandleA('! 000 SAPBench.asi')
if module == nil then module = ffi.C.GetModuleHandleA('SanAndreasPerformance.asi') end
local gate
if module ~= nil then
    local proc = ffi.C.GetProcAddress(module, 'SapBenchReplayAllowed')
    if proc == nil then proc = ffi.C.GetProcAddress(module, '_SapBenchReplayAllowed') end
    if proc ~= nil then gate = ffi.cast('int (__cdecl *)(void)', proc) end
end

local function check(predicate)
    if type(predicate) ~= 'function' then return false end
    local ok, available = pcall(predicate)
    return ok and available == true
end

-- A loaded module alone is insufficient to qualify a local world.
-- Use the documented readiness predicate and reject unavailable clients.
function client.ready()
    return gate ~= nil and gate() ~= 0 and check(isSampAvailable)
end

function client.spawned()
    return client.ready() and check(sampIsLocalPlayerSpawned)
end

function client.deliver(record, encode)
    if not client.ready() then
        print('SAP benchmark semantic player: local SA-MP world unavailable')
        return false
    end
    local rpc = record.source == 'rpc'
    if not rpc and record.source ~= 'packet' then return false end
    -- The schema adapter already checked the name, identifier, and typed
    -- fields. Only local receive handlers may be invoked inside this gate.
    local handler = rpc and raknetEmulRpcReceiveBitStream or raknetEmulPacketReceiveBitStream
    if type(handler) ~= 'function' then return false end
    local stream = raknetNewBitStream()
    if not stream or stream == 0 then return false end
    local accepted, result = pcall(function()
        if not rpc then
            -- The installed SAMP.Lua packet decoder skips the identifier.
            raknetBitStreamWriteInt8(stream, record.id > 127 and record.id - 256 or record.id)
        end
        encode(stream)
        if raknetBitStreamGetNumberOfBitsUsed(stream) > 8 * 1024 * 1024 or gate() == 0 then
            return false
        end
        return handler(record.id, stream) ~= false
    end)
    raknetDeleteBitStream(stream)
    return accepted and result == true
end

return client
