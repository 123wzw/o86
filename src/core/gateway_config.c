#include "gateway_config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

void gateway_config_defaults(app_config_t *config) {
    if (!config) return;

    memset(config, 0, sizeof(*config));

    config->gateway.mqtt_port = 1883;
    strncpy(config->gateway.lua_lib_path, "lua/libs",
        sizeof(config->gateway.lua_lib_path) - 1);
    strncpy(config->gateway.rules_path, "lua/rules",
        sizeof(config->gateway.rules_path) - 1);
    config->gateway.log_level = 3;
    config->gateway.daemon_mode = false;

    config->gateway.mqtt_batching_enabled = true;
    config->gateway.mqtt_buffer_pool_size = MQTT_BUFFER_POOL_SIZE;
    config->gateway.mqtt_flush_interval_ms = MQTT_BUFFER_FLUSH_INTERVAL_MS;
    config->gateway.mqtt_flush_threshold = MQTT_BUFFER_FLUSH_THRESHOLD;

    config->gateway.cloud_batch_size = CLOUD_MAX_BATCH_SIZE;
    config->gateway.cloud_flush_interval_ms = CLOUD_BATCH_FLUSH_INTERVAL_MS;

    config->gateway.enable_data_change_detection = true;
    config->gateway.enable_performance_stats = true;

    strncpy(config->cloud.url, "https://iot.example.com",
        sizeof(config->cloud.url) - 1);
    config->cloud.verify_peer = true;
    config->cloud.verify_host = true;
    config->cloud.timeout_ms = 10000;
}

static char *trim(char *str) {
    while (*str && isspace((unsigned char)*str)) str++;
    char *end = str + strlen(str) - 1;
    while (end > str && isspace((unsigned char)*end)) *end-- = '\0';
    return str;
}

static bool parse_bool(const char *val) {
    if (strcasecmp(val, "true") == 0 || strcasecmp(val, "yes") == 0 ||
        strcasecmp(val, "1") == 0 || strcasecmp(val, "on") == 0) {
        return true;
    }
    return false;
}

int gateway_config_parse_plc_tags(const char *line, modbus_tag_t *tag) {
    if (!line || !tag) return -1;

    char buf[512];
    strncpy(buf, line, sizeof(buf) - 1);

    int field = 0;
    char *token = strtok(buf, ",");
    while (token && field < 8) {
        char *val = trim(token);

        switch (field) {
            case 0:
                strncpy(tag->name, val, sizeof(tag->name) - 1);
                break;
            case 1:
                if (strcasecmp(val, "hr") == 0 || strcasecmp(val, "holding") == 0)
                    tag->fc = MODBUS_FC_READ_HOLDING_REGISTERS;
                else if (strcasecmp(val, "ir") == 0 || strcasecmp(val, "input") == 0)
                    tag->fc = MODBUS_FC_READ_INPUT_REGISTERS;
                else if (strcasecmp(val, "coil") == 0)
                    tag->fc = MODBUS_FC_READ_COILS;
                else if (strcasecmp(val, "di") == 0 || strcasecmp(val, "discrete") == 0)
                    tag->fc = MODBUS_FC_READ_DISCRETE_INPUTS;
                else
                    return -1;
                break;
            case 2:
                tag->start_addr = (uint16_t)strtol(val, NULL, 10);
                break;
            case 3:
                tag->count = (uint16_t)strtol(val, NULL, 10);
                break;
            case 4:
                if (strcasecmp(val, "uint16") == 0) tag->data_type = MODBUS_DATA_TYPE_UINT16;
                else if (strcasecmp(val, "int16") == 0) tag->data_type = MODBUS_DATA_TYPE_INT16;
                else if (strcasecmp(val, "uint32") == 0) tag->data_type = MODBUS_DATA_TYPE_UINT32;
                else if (strcasecmp(val, "int32") == 0) tag->data_type = MODBUS_DATA_TYPE_INT32;
                else if (strcasecmp(val, "float32") == 0 || strcasecmp(val, "float") == 0)
                    tag->data_type = MODBUS_DATA_TYPE_FLOAT32;
                else if (strcasecmp(val, "float64") == 0 || strcasecmp(val, "double") == 0)
                    tag->data_type = MODBUS_DATA_TYPE_FLOAT64;
                else if (strcasecmp(val, "coil") == 0) tag->data_type = MODBUS_DATA_TYPE_COIL;
                else if (strcasecmp(val, "discrete") == 0) tag->data_type = MODBUS_DATA_TYPE_DISCRETE;
                else
                    return -1;
                break;
            case 5:
                tag->scale = strtod(val, NULL);
                break;
            case 6:
                tag->offset = strtod(val, NULL);
                break;
            case 7:
                tag->slave_id = (int)strtol(val, NULL, 10);
                break;
        }

        field++;
        token = strtok(NULL, ",");
    }

    if (field < 5) return -1;
    if (tag->count == 0) tag->count = 1;
    if (tag->scale == 0) tag->scale = 1.0;

    return 0;
}

int gateway_config_load(const char *path, app_config_t *config) {
    if (!config) return EG_INVALID;

    gateway_config_defaults(config);

    if (!path) return EG_OK;

    FILE *f = fopen(path, "r");
    if (!f) {
        EG_LOG_WARN("Config file not found: %s, using defaults", path);
        return EG_OK;
    }

    char line[1024];
    char section[64] = "";
    plc_device_config_t *current_plc = NULL;

    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r')) {
            line[--len] = '\0';
        }

        if (len == 0 || line[0] == '#') continue;

        if (line[0] == '[' && line[len-1] == ']') {
            line[len-1] = '\0';
            strncpy(section, line + 1, sizeof(section) - 1);
            trim(section);

            if (strncmp(section, "plc:", 4) == 0) {
                if (config->plc_device_count >= 16) continue;
                current_plc = &config->plc_devices[config->plc_device_count++];
                memset(current_plc, 0, sizeof(plc_device_config_t));
                strncpy(current_plc->device_id, section + 4,
                    sizeof(current_plc->device_id) - 1);
                current_plc->port = 502;
                current_plc->slave_id = 1;
                current_plc->poll_interval_ms = 1000;
            } else {
                current_plc = NULL;
            }
            continue;
        }

        char *eq = strchr(line, '=');
        if (!eq) continue;

        *eq = '\0';
        char *key = trim(line);
        char *val = trim(eq + 1);

        if (current_plc) {
            if (strcmp(key, "host") == 0) {
                strncpy(current_plc->host, val, sizeof(current_plc->host) - 1);
            } else if (strcmp(key, "port") == 0) {
                current_plc->port = (int)strtol(val, NULL, 10);
            } else if (strcmp(key, "slave_id") == 0) {
                current_plc->slave_id = (int)strtol(val, NULL, 10);
            } else if (strcmp(key, "poll_interval") == 0) {
                current_plc->poll_interval_ms = (int)strtol(val, NULL, 10);
            } else if (strcmp(key, "tags") == 0 || strncmp(key, "tag", 3) == 0) {
                if (current_plc->tag_count < 32) {
                    modbus_tag_t tag = {0};
                    if (gateway_config_parse_plc_tags(val, &tag) == 0) {
                        current_plc->tags[current_plc->tag_count++] = tag;
                    }
                }
            }
        } else if (strcmp(section, "gateway") == 0) {
            if (strcmp(key, "mqtt_port") == 0) {
                config->gateway.mqtt_port = (int)strtol(val, NULL, 10);
            } else if (strcmp(key, "lua_lib_path") == 0) {
                strncpy(config->gateway.lua_lib_path, val,
                    sizeof(config->gateway.lua_lib_path) - 1);
            } else if (strcmp(key, "rules_path") == 0) {
                strncpy(config->gateway.rules_path, val,
                    sizeof(config->gateway.rules_path) - 1);
            } else if (strcmp(key, "log_file") == 0) {
                strncpy(config->gateway.log_file, val,
                    sizeof(config->gateway.log_file) - 1);
            } else if (strcmp(key, "log_level") == 0) {
                config->gateway.log_level = (int)strtol(val, NULL, 10);
            } else if (strcmp(key, "daemon") == 0) {
                config->gateway.daemon_mode = parse_bool(val);
            } else if (strcmp(key, "mqtt_batching") == 0) {
                config->gateway.mqtt_batching_enabled = parse_bool(val);
            } else if (strcmp(key, "mqtt_buffer_size") == 0) {
                config->gateway.mqtt_buffer_pool_size = (int)strtol(val, NULL, 10);
            } else if (strcmp(key, "mqtt_flush_interval") == 0) {
                config->gateway.mqtt_flush_interval_ms = (int)strtol(val, NULL, 10);
            } else if (strcmp(key, "mqtt_flush_threshold") == 0) {
                config->gateway.mqtt_flush_threshold = (int)strtol(val, NULL, 10);
            } else if (strcmp(key, "cloud_batch_size") == 0) {
                config->gateway.cloud_batch_size = (int)strtol(val, NULL, 10);
            } else if (strcmp(key, "cloud_flush_interval") == 0) {
                config->gateway.cloud_flush_interval_ms = (int)strtol(val, NULL, 10);
            } else if (strcmp(key, "data_change_detection") == 0) {
                config->gateway.enable_data_change_detection = parse_bool(val);
            } else if (strcmp(key, "performance_stats") == 0) {
                config->gateway.enable_performance_stats = parse_bool(val);
            }
        } else if (strcmp(section, "cloud") == 0) {
            if (strcmp(key, "url") == 0) {
                strncpy(config->cloud.url, val, sizeof(config->cloud.url) - 1);
            } else if (strcmp(key, "auth_token") == 0) {
                strncpy(config->cloud.auth_token, val,
                    sizeof(config->cloud.auth_token) - 1);
            } else if (strcmp(key, "device_id") == 0) {
                strncpy(config->cloud.device_id, val,
                    sizeof(config->cloud.device_id) - 1);
            } else if (strcmp(key, "verify_peer") == 0) {
                config->cloud.verify_peer = parse_bool(val);
            } else if (strcmp(key, "verify_host") == 0) {
                config->cloud.verify_host = parse_bool(val);
            } else if (strcmp(key, "timeout_ms") == 0) {
                config->cloud.timeout_ms = strtol(val, NULL, 10);
            } else if (strcmp(key, "ca_cert") == 0) {
                strncpy(config->cloud.ca_cert_path, val,
                    sizeof(config->cloud.ca_cert_path) - 1);
            } else if (strcmp(key, "client_cert") == 0) {
                strncpy(config->cloud.client_cert_path, val,
                    sizeof(config->cloud.client_cert_path) - 1);
            } else if (strcmp(key, "client_key") == 0) {
                strncpy(config->cloud.client_key_path, val,
                    sizeof(config->cloud.client_key_path) - 1);
            }
        }
    }

    fclose(f);
    EG_LOG_INFO("Loaded configuration from %s", path);
    EG_LOG_INFO("  PLC devices: %d", config->plc_device_count);
    return EG_OK;
}
