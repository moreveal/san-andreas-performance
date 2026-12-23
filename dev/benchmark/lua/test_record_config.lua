local directory = arg[1]
package.path = directory .. '/?.lua;' .. package.path
function script_name() end
function getGameDirectory() return [[C:\Game]] end

local environment, data = {}, nil
os.getenv = function(key) return environment[key] end
io.open = function(path, mode)
    assert(path == [[C:\Game/SAPBenchRecord.ini]] and mode == 'rb')
    if not data then return nil end
    return {
        read = function(_, bytes) assert(bytes == 8193); return data:sub(1, bytes) end,
        close = function() end,
    }
end

dofile(directory .. '/sapbench_record.lua')
local ffi = require 'ffi'
assert(ffi.sizeof('SapBenchGameplayInitialization') == 316)
assert(ffi.offsetof('SapBenchGameplayInitialization', 'vehicleModels') == 104)
local config
for i = 1, 32 do
    local name, value = debug.getupvalue(main, i)
    if name == 'recording_config' then config = value; break end
end
assert(config)
assert(config() == nil)
data = '\239\187\191[Recording]\r\nSemanticTape = C:\\test\\events.sapevent\r\n' ..
    'NativeTape=C:\\test\\native.sapctrl\r\nCheckpoints=C:\\test\\checkpoints.bin\r\nSeconds=15\r\n'
local path, seconds = config()
assert(path == [[C:\test\events.sapevent]] and seconds == 15)
environment.SAP_BENCHMARK_SEMANTIC_TAPE = [[D:\test\env.sapevent]]
environment.SAP_BENCHMARK_SECONDS = '25'
path, seconds = config()
assert(path == [[D:\test\env.sapevent]] and seconds == 25)
environment = {}
data = '[Recording]\nSemanticTape=relative.sapevent\n'
assert(config() == nil)
data = '[Recording]\nSemanticTape=C:/x\nsemanticTape=C:/y\n'
assert(config() == nil)
data = string.rep('x', 8193)
assert(config() == nil)
print('private recording sidecar config tests passed')
