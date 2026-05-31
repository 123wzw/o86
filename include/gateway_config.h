#ifndef EDGE_GATEWAY_CONFIG_H
#define EDGE_GATEWAY_CONFIG_H

#include "common.h"
#include "modbus_tcp.h"
#include "https_client.h"

typedef struct {
    int mqtt_port;
    char lua_lib_path[512];
    char rules_path[512];
    char config_path[512];
    char log_file[512];
    bool daemon_mode;
    int log_level;

    bool mqtt_batching_enabled;
    int mqtt_buffer_pool_size;
    int mqtt_flush_interval_ms;
    int mqtt_flush_threshold;

    int cloud_batch_size;
    int cloud_flush_interval_ms;

    bool enable_data_change_detection;
    bool enable_performance_stats;
} gateway_config_t;

typedef struct {
    char device_id[64];
    char host[128];
    int port;
    int slave_id;
    int poll_interval_ms;
    modbus_tag_t tags[32];
    int tag_count;
} plc_device_config_t;

typedef struct {
    gateway_config_t gateway;
    https_config_t cloud;
    plc_device_config_t plc_devices[16];
    int plc_device_count;
} app_config_t;

int gateway_config_load(const char *path, app_config_t *config);
void gateway_config_defaults(app_config_t *config);
int gateway_config_parse_plc_tags(const char *line, modbus_tag_t *tag);

#endif
