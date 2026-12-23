-- Versioned, typed local gameplay event journal. LuaJIT 2.1 / MoonLoader.
-- Never evaluate recorded strings as Lua source.
local ffi = require 'ffi'
local tape = {}

local MAGIC = 'SAPEVNT1'
local MAX_RECORD = 1024 * 1024
local MAX_TABLE = 16384
local MAX_DEPTH = 32
local MAX_BYTES = 1024 * 1024 * 1024

local function u32(n)
    assert(n >= 0 and n <= 4294967295 and n == math.floor(n), 'invalid u32')
    return string.char(n % 256, math.floor(n / 256) % 256,
                       math.floor(n / 65536) % 256, math.floor(n / 16777216) % 256)
end

local function get_u32(bytes, offset)
    local a, b, c, d = bytes:byte(offset, offset + 3)
    assert(d, 'truncated u32')
    return a + b * 256 + c * 65536 + d * 16777216, offset + 4
end

local function finite(n)
    return n == n and n ~= math.huge and n ~= -math.huge
end

local function order(a, b)
    local ta, tb = type(a), type(b)
    if ta ~= tb then return ta < tb end
    return a < b
end

local function encode_value(value, parts, depth, ancestors, budget)
    assert(depth <= MAX_DEPTH, 'event nesting limit')
    local kind = type(value)
    if kind == 'nil' then
        parts[#parts + 1] = 'n'
    elseif kind == 'boolean' then
        parts[#parts + 1] = value and 'y' or 'f'
    elseif kind == 'number' then
        assert(finite(value), 'nonfinite event number')
        parts[#parts + 1] = 'd' .. ffi.string(ffi.new('double[1]', value), 8)
    elseif kind == 'string' then
        assert(#value <= MAX_RECORD, 'event string limit')
        budget.bytes = budget.bytes + #value
        assert(budget.bytes <= MAX_RECORD, 'event record limit')
        parts[#parts + 1] = 's' .. u32(#value)
        parts[#parts + 1] = value
    elseif kind == 'table' then
        assert(not ancestors[value], 'cyclic event value')
        ancestors[value] = true
        local keys = {}
        for key in pairs(value) do
            assert(type(key) == 'number' or type(key) == 'string', 'unsupported event key')
            keys[#keys + 1] = key
            assert(#keys <= MAX_TABLE, 'event table limit')
        end
        budget.entries = budget.entries + #keys
        assert(budget.entries <= MAX_TABLE, 'event entry limit')
        table.sort(keys, order)
        parts[#parts + 1] = 't' .. u32(#keys)
        for _, key in ipairs(keys) do
            encode_value(key, parts, depth + 1, ancestors, budget)
            encode_value(value[key], parts, depth + 1, ancestors, budget)
        end
        ancestors[value] = nil
    else
        error('unsupported event value: ' .. kind)
    end
end

function tape.encode(value)
    local parts = {}
    encode_value(value, parts, 0, {}, {bytes = 0, entries = 0})
    local bytes = table.concat(parts)
    assert(#bytes <= MAX_RECORD, 'event record limit')
    return bytes
end

local function decode_value(bytes, offset, depth, budget)
    assert(depth <= MAX_DEPTH and offset <= #bytes, 'truncated event')
    local tag = bytes:sub(offset, offset)
    offset = offset + 1
    if tag == 'n' then return nil, offset end
    if tag == 'y' then return true, offset end
    if tag == 'f' then return false, offset end
    if tag == 'd' then
        assert(offset + 7 <= #bytes, 'truncated double')
        local value = ffi.new('double[1]')
        ffi.copy(value, bytes:sub(offset, offset + 7), 8)
        assert(finite(value[0]), 'nonfinite event number')
        return value[0], offset + 8
    end
    if tag == 's' then
        local length
        length, offset = get_u32(bytes, offset)
        assert(length <= MAX_RECORD and offset + length - 1 <= #bytes, 'truncated event string')
        return bytes:sub(offset, offset + length - 1), offset + length
    end
    if tag == 't' then
        local count
        count, offset = get_u32(bytes, offset)
        budget.entries = budget.entries + count
        assert(count <= MAX_TABLE and budget.entries <= MAX_TABLE, 'event entry limit')
        local result = {}
        for _ = 1, count do
            local key, value
            key, offset = decode_value(bytes, offset, depth + 1, budget)
            assert(type(key) == 'number' or type(key) == 'string', 'invalid event key')
            assert(result[key] == nil, 'duplicate event key')
            value, offset = decode_value(bytes, offset, depth + 1, budget)
            assert(value ~= nil, 'nil table value')
            result[key] = value
        end
        return result, offset
    end
    error('unknown event value tag')
end

function tape.decode(bytes)
    assert(#bytes <= MAX_RECORD, 'event record limit')
    local value, offset = decode_value(bytes, 1, 0, {entries = 0})
    assert(offset == #bytes + 1, 'trailing event bytes')
    return value
end

local function exists(path)
    local file = io.open(path, 'rb')
    if not file then return false end
    file:close()
    return true
end

function tape.writer(path, metadata)
    assert(type(path) == 'string' and #path > 0, 'event tape path required')
    local partial = path .. '.part'
    assert(not exists(path) and not exists(partial), 'event tape destination already exists')
    local file = assert(io.open(partial, 'wb'))
    assert(file:write(MAGIC))
    local writer = {count = 0, bytes = #MAGIC}
    function writer:append(record)
        assert(file, 'closed tape')
        local payload = tape.encode(record)
        assert(self.bytes + 4 + #payload <= MAX_BYTES, 'event tape capacity')
        assert(file:write(u32(#payload), payload))
        self.bytes = self.bytes + 4 + #payload
        self.count = self.count + 1
    end
    function writer:finish(status)
        self:append({kind = 'end', records = self.count, status = status})
        assert(file:close())
        file = nil
        assert(not exists(path), 'event tape destination appeared')
        assert(os.rename(partial, path))
    end
    function writer:abort()
        if file then file:close(); file = nil end
    end
    writer:append({kind = 'header', schema = 1, metadata = metadata})
    return writer
end

function tape.reader(path)
    local file = assert(io.open(path, 'rb'))
    assert(file:read(8) == MAGIC, 'unsupported event tape')
    local reader = {records = 0, bytes = 8}
    function reader:next()
        assert(file, 'closed tape')
        local prefix = file:read(4)
        if not prefix then return nil end
        assert(#prefix == 4, 'truncated event record')
        local size = get_u32(prefix, 1)
        assert(size > 0 and size <= MAX_RECORD and self.bytes + size + 4 <= MAX_BYTES, 'invalid event size')
        local bytes = file:read(size)
        assert(bytes and #bytes == size, 'truncated event payload')
        self.records = self.records + 1
        self.bytes = self.bytes + 4 + size
        return tape.decode(bytes)
    end
    function reader:close()
        if file then file:close(); file = nil end
    end
    function reader:rewind()
        assert(file, 'closed tape')
        assert(file:seek('set', #MAGIC))
        self.records, self.bytes = 0, #MAGIC
    end
    return reader
end

return tape
