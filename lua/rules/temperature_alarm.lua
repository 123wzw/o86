-- 温度报警规则
-- 当温度超过阈值时触发报警

local CONFIG = {
    alarm_threshold = 50.0,
    warning_threshold = 40.0,
    alarm_level = "critical",
    warning_level = "warning",
    tag_name = "temperature",
    cooldown_ms = 30000
}

local last_alarm_time = 0

function process()
    local temp = gw.get_tag(CONFIG.tag_name)
    local device_id = gw.get_device_id()

    if temp == nil then
        gw.log("warn", "Temperature tag not found")
        return false
    end

    local now = gw.get_timestamp()

    if temp > CONFIG.alarm_threshold then
        if now - last_alarm_time > CONFIG.cooldown_ms then
            gw.log("error", string.format(
                "Temperature %.2f°C exceeds alarm threshold %.2f°C on %s",
                temp, CONFIG.alarm_threshold, device_id))

            gw.trigger_action("alarm", string.format(
                "%s:Temperature %.2f°C exceeds threshold on %s",
                CONFIG.alarm_level, temp, device_id))

            last_alarm_time = now
        end
        return true

    elseif temp > CONFIG.warning_threshold then
        gw.log("info", string.format(
            "Temperature %.2f°C exceeds warning threshold %.2f°C on %s",
            temp, CONFIG.warning_threshold, device_id))

        gw.trigger_action("alarm", string.format(
            "%s:Temperature %.2f°C high on %s",
            CONFIG.warning_level, temp, device_id))
        return true
    end

    return false
end
