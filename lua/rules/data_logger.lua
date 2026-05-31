-- 数据记录规则
-- 将重要数据点发布到特定MQTT主题供记录

local CONFIG = {
    output_topic = "data/log",
    tags_to_log = {"temperature", "humidity", "pressure"},
    interval_ms = 5000
}

local last_log_time = 0

function process()
    local now = gw.get_timestamp()
    if now - last_log_time < CONFIG.interval_ms then
        return false
    end

    local tags = gw.get_tags()
    local device_id = gw.get_device_id()

    local payload_parts = {}
    table.insert(payload_parts, string.format('"device_id":"%s"', device_id))
    table.insert(payload_parts, string.format('"timestamp":%d', now))

    for _, tag_name in ipairs(CONFIG.tags_to_log) do
        local value = tags[tag_name]
        if value ~= nil then
            if type(value) == "number" then
                table.insert(payload_parts,
                    string.format('"%s":%g', tag_name, value))
            else
                table.insert(payload_parts,
                    string.format('"%s":"%s"', tag_name, tostring(value)))
            end
        end
    end

    local payload = "{" .. table.concat(payload_parts, ",") .. "}"
    gw.trigger_action("publish", CONFIG.output_topic .. ":" .. payload)

    last_log_time = now
    gw.log("info", string.format("Logged %d tags for %s",
        #CONFIG.tags_to_log, device_id))

    return true
end
