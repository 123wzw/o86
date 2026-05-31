-- 高级温度监控规则
-- 使用Lua标准库实现带滞回、冷却和移动平均的温度监控

local utils = require("utils")
local alarm = require("alarm")

local CONFIG = {
    tag_name = "temperature",
    high_threshold = 50.0,
    low_threshold = 48.0,
    warning_threshold = 40.0,
    alarm_cooldown = 30000,
    avg_window_size = 5
}

local temp_avg = utils.moving_average(CONFIG.avg_window_size)
local temp_alarm = alarm.hysteresis(
    CONFIG.high_threshold,
    CONFIG.low_threshold,
    false
)

local cooldown = utils.throttle(CONFIG.alarm_cooldown)

local send_alarm = function(level, temp, device_id)
    local msg = string.format(
        "Temperature %.2f°C on %s", temp, device_id)
    gw.trigger_action("alarm", string.format("%s:%s", level, msg))
    gw.log("error", string.format("[ALARM] %s", msg))
end

function process()
    local temp_raw = gw.get_tag(CONFIG.tag_name)
    local device_id = gw.get_device_id()

    if temp_raw == nil then
        gw.log("warn", "Temperature tag not found")
        return false
    end

    local temp = temp_avg(temp_raw)
    local now = gw.get_timestamp()

    if temp_alarm(temp) then
        cooldown(send_alarm, "critical", temp, device_id)
        return true

    elseif temp > CONFIG.warning_threshold then
        gw.log("info", string.format(
            "Temperature %.2f°C (avg: %.2f°C) high on %s",
            temp_raw, temp, device_id))
        return true
    end

    return false
end
