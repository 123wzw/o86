-- 压力监控规则
-- 监控压力变化率，快速变化时发出警告

local CONFIG = {
    max_pressure = 10.0,
    min_pressure = 0.5,
    max_change_rate = 2.0,
    tag_name = "pressure"
}

local last_pressure = nil
local last_time = nil

function process()
    local pressure = gw.get_tag(CONFIG.tag_name)
    local device_id = gw.get_device_id()
    local now = gw.get_timestamp()

    if pressure == nil then
        return false
    end

    if pressure > CONFIG.max_pressure then
        gw.log("error", string.format(
            "Pressure %.2f bar exceeds maximum %.2f bar on %s",
            pressure, CONFIG.max_pressure, device_id))

        gw.trigger_action("alarm", string.format(
            "critical:Pressure too high (%.2f bar) on %s",
            pressure, device_id))
        return true
    end

    if pressure < CONFIG.min_pressure then
        gw.log("warn", string.format(
            "Pressure %.2f bar below minimum %.2f bar on %s",
            pressure, CONFIG.min_pressure, device_id))

        gw.trigger_action("alarm", string.format(
            "warning:Pressure too low (%.2f bar) on %s",
            pressure, device_id))
        return true
    end

    if last_pressure ~= nil and last_time ~= nil then
        local dt = (now - last_time) / 1000.0
        if dt > 0 then
            local rate = math.abs(pressure - last_pressure) / dt
            if rate > CONFIG.max_change_rate then
                gw.log("warn", string.format(
                    "Pressure changing too fast: %.2f bar/s on %s",
                    rate, device_id))

                gw.trigger_action("alarm", string.format(
                    "warning:Pressure rapid change (%.2f bar/s) on %s",
                    rate, device_id))
                last_pressure = pressure
                last_time = now
                return true
            end
        end
    end

    last_pressure = pressure
    last_time = now
    return false
end
