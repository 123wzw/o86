-- 湿度监控规则
-- 监控湿度范围，超出正常范围时发出警告

local CONFIG = {
    min_humidity = 20.0,
    max_humidity = 80.0,
    tag_name = "humidity"
}

function process()
    local humidity = gw.get_tag(CONFIG.tag_name)
    local device_id = gw.get_device_id()

    if humidity == nil then
        return false
    end

    if humidity < CONFIG.min_humidity then
        gw.log("warn", string.format(
            "Humidity %.2f%% below minimum %.2f%% on %s",
            humidity, CONFIG.min_humidity, device_id))

        gw.trigger_action("alarm", string.format(
            "warning:Humidity too low (%.2f%%) on %s",
            humidity, device_id))
        return true

    elseif humidity > CONFIG.max_humidity then
        gw.log("warn", string.format(
            "Humidity %.2f%% above maximum %.2f%% on %s",
            humidity, CONFIG.max_humidity, device_id))

        gw.trigger_action("alarm", string.format(
            "warning:Humidity too high (%.2f%%) on %s",
            humidity, device_id))
        return true
    end

    return false
end
