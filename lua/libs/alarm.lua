-- Edge Gateway Alarm Library
-- Helper functions for alarm management

local _M = {}

local alarm_states = {}

function _M.create_alarm(config)
    local alarm = {
        id = config.id or "unnamed",
        level = config.level or "warning",
        cooldown_ms = config.cooldown_ms or 60000,
        last_triggered = 0,
        enabled = true,
        message_template = config.message_template or "Alarm triggered: %s",
        on_trigger = config.on_trigger
    }

    function alarm:trigger(message, data)
        if not self.enabled then return false end

        local now = gw.get_timestamp()
        if now - self.last_triggered < self.cooldown_ms then
            return false
        end

        self.last_triggered = now

        local msg = string.format(self.message_template, message or self.id)
        gw.log(string.lower(self.level), string.format("[ALARM %s] %s", self.id, msg))

        gw.trigger_action("alarm", string.format("%s:%s", self.level, msg))

        if type(self.on_trigger) == "function" then
            self.on_trigger(self, message, data)
        end

        alarm_states[self.id] = {
            triggered = true,
            level = self.level,
            message = msg,
            timestamp = now
        }

        return true
    end

    function alarm:reset()
        self.last_triggered = 0
        alarm_states[self.id] = nil
    end

    function alarm:enable()
        self.enabled = true
    end

    function alarm:disable()
        self.enabled = false
    end

    return alarm
end

function _M.high_alarm(tag_name, threshold, config)
    config = config or {}
    config.id = config.id or tag_name .. "_high"
    config.message_template = config.message_template or
        tag_name .. " value %.2f exceeds high threshold %.2f"

    local alarm = _M.create_alarm(config)

    function alarm:check()
        local value = gw.get_tag_number(tag_name)
        if value == nil then return false end

        if value > threshold then
            return self:trigger(string.format(
                self.message_template, value, threshold))
        end
        return false
    end

    return alarm
end

function _M.low_alarm(tag_name, threshold, config)
    config = config or {}
    config.id = config.id or tag_name .. "_low"
    config.message_template = config.message_template or
        tag_name .. " value %.2f below low threshold %.2f"

    local alarm = _M.create_alarm(config)

    function alarm:check()
        local value = gw.get_tag_number(tag_name)
        if value == nil then return false end

        if value < threshold then
            return self:trigger(string.format(
                self.message_template, value, threshold))
        end
        return false
    end

    return alarm
end

function _M.range_alarm(tag_name, min, max, config)
    config = config or {}
    config.id = config.id or tag_name .. "_range"

    local high_alarm = _M.high_alarm(tag_name, max, {
        id = config.id .. "_high",
        level = config.level,
        cooldown_ms = config.cooldown_ms
    })

    local low_alarm = _M.low_alarm(tag_name, min, {
        id = config.id .. "_low",
        level = config.level,
        cooldown_ms = config.cooldown_ms
    })

    local alarm = _M.create_alarm(config)

    function alarm:check()
        local h = high_alarm:check()
        local l = low_alarm:check()
        return h or l
    end

    function alarm:reset()
        high_alarm:reset()
        low_alarm:reset()
    end

    return alarm
end

function _M.change_alarm(tag_name, max_change_per_sec, config)
    config = config or {}
    config.id = config.id or tag_name .. "_change"

    local alarm = _M.create_alarm(config)
    local last_value = nil
    local last_time = nil

    function alarm:check()
        local value = gw.get_tag_number(tag_name)
        local now = gw.get_timestamp()

        if value == nil then return false end

        if last_value ~= nil and last_time ~= nil then
            local dt = (now - last_time) / 1000.0
            if dt > 0 then
                local rate = math.abs(value - last_value) / dt
                if rate > max_change_per_sec then
                    return self:trigger(string.format(
                        "%s changing too fast: %.2f units/sec", tag_name, rate))
                end
            end
        end

        last_value = value
        last_time = now
        return false
    end

    return alarm
end

function _M.get_alarm_state(alarm_id)
    return alarm_states[alarm_id]
end

function _M.get_all_alarms()
    return alarm_states
end

return _M
