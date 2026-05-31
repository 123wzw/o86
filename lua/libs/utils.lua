-- Edge Gateway Utility Library
-- Common helper functions for rule scripts

local _M = {}

function _M.clamp(value, min, max)
    return math.max(min, math.min(max, value))
end

function _M.lerp(a, b, t)
    return a + (b - a) * t
end

function _M.map(value, in_min, in_max, out_min, out_max)
    return (value - in_min) * (out_max - out_min) / (in_max - in_min) + out_min
end

function _M.deadband(value, setpoint, deadband)
    if math.abs(value - setpoint) <= deadband then
        return setpoint
    end
    return value
end

function _M.moving_average(window_size)
    local window = {}
    local sum = 0
    return function(value)
        table.insert(window, value)
        sum = sum + value
        if #window > window_size then
            sum = sum - table.remove(window, 1)
        end
        return sum / #window
    end
end

function _M.rate_limit(max_per_second)
    local last_call = 0
    local min_interval = 1000 / max_per_second
    return function()
        local now = gw.get_timestamp()
        if now - last_call >= min_interval then
            last_call = now
            return true
        end
        return false
    end
end

function _M.hysteresis(threshold_high, threshold_low, initial_state)
    local state = initial_state or false
    return function(value)
        if value > threshold_high then
            state = true
        elseif value < threshold_low then
            state = false
        end
        return state
    end
end

function _M.throttle(cooldown_ms)
    local last_time = 0
    return function(fn, ...)
        local now = gw.get_timestamp()
        if now - last_time >= cooldown_ms then
            last_time = now
            return fn(...)
        end
        return nil
    end
end

function _M.format_number(num, decimals)
    decimals = decimals or 2
    return string.format("%." .. decimals .. "f", num)
end

function _M.get_all_tags()
    return gw.get_tags()
end

function _M.has_tag(name)
    return gw.get_tag(name) ~= nil
end

function _M.get_tag_number(name, default)
    local val = gw.get_tag(name)
    if val == nil then return default end
    return tonumber(val) or default
end

function _M.get_tag_string(name, default)
    local val = gw.get_tag(name)
    if val == nil then return default end
    return tostring(val)
end

return _M
