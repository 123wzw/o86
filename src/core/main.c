#include "common.h"
#include "mqtt_broker.h"
#include "rule_engine.h"
#include "modbus_tcp.h"
#include "plc_driver.h"
#include "https_client.h"
#include "cloud_manager.h"
#include "gateway_config.h"
#include "gw_control.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <getopt.h>

static volatile sig_atomic_t g_running = 1;

static mqtt_broker_t *g_mqtt = NULL;
static rule_engine_t *g_rules = NULL;
static plc_driver_t *g_plc = NULL;
static cloud_manager_t *g_cloud = NULL;
static gw_control_server_t *g_control = NULL;
static pthread_t g_stats_thread;
static app_config_t g_config;

static int gw_control_handler(int cmd, const char *rule_id,
    gw_control_response_t *resp, void *user_data) {

    (void)user_data;

    switch (cmd) {
        case GW_CMD_RELOAD_ALL:
            if (g_rules) {
                rule_engine_set_watch_path(g_rules, g_config.gateway.rules_path);
                int loaded = rule_engine_reload_all(g_rules);
                resp->status = 0;
                snprintf(resp->message, sizeof(resp->message),
                    "All rules reloaded successfully");
                resp->rule_count = loaded;
            } else {
                resp->status = -1;
                snprintf(resp->message, sizeof(resp->message),
                    "Rule engine not available");
            }
            break;

        case GW_CMD_RELOAD_RULE:
            if (g_rules && rule_id && rule_id[0]) {
                int ret = rule_engine_reload_rule(g_rules, rule_id);
                if (ret == EG_OK) {
                    resp->status = 0;
                    snprintf(resp->message, sizeof(resp->message),
                        "Rule '%s' reloaded successfully", rule_id);
                } else {
                    resp->status = -1;
                    snprintf(resp->message, sizeof(resp->message),
                        "Failed to reload rule '%s'", rule_id);
                }
            } else {
                resp->status = -1;
                snprintf(resp->message, sizeof(resp->message),
                    "Rule engine not available or invalid rule ID");
            }
            break;

        case GW_CMD_STATUS:
            resp->status = 0;
            snprintf(resp->message, sizeof(resp->message), "Gateway running normally");
            resp->rule_count = g_rules ? rule_engine_get_rule_count(g_rules) : 0;
            resp->pending_data_count = g_cloud ? cloud_manager_get_persistent_count(g_cloud) : 0;
            resp->network_online = g_cloud ? cloud_manager_is_online(g_cloud) : false;
            break;

        case GW_CMD_CHECK_NETWORK:
            if (g_cloud) {
                cloud_manager_force_reconnect(g_cloud);
                resp->status = 0;
                snprintf(resp->message, sizeof(resp->message),
                    "Network reconnection triggered");
            } else {
                resp->status = -1;
                snprintf(resp->message, sizeof(resp->message),
                    "Cloud manager not available");
            }
            break;

        default:
            resp->status = -1;
            snprintf(resp->message, sizeof(resp->message), "Unknown command");
            break;
    }

    return 0;
}

static void *stats_thread_func(void *arg) {
    (void)arg;

    EG_LOG_INFO("Performance stats thread started");

    while (g_running && g_config.gateway.enable_performance_stats) {
        sleep(10);

        EG_LOG_INFO("=== Performance Stats ===");

        if (g_mqtt) {
            EG_LOG_INFO("MQTT buffer queue size: %d",
                mqtt_broker_get_buffer_queue_size(g_mqtt));
        }

        if (g_cloud) {
            EG_LOG_INFO("Cloud upload queue size: %d",
                cloud_manager_get_queue_size(g_cloud));
        }

        if (g_plc && g_config.plc_device_count > 0) {
            for (int i = 0; i < g_config.plc_device_count; i++) {
                plc_stats_t stats;
                if (plc_driver_get_stats(g_plc, g_config.plc_devices[i].device_id, &stats) == EG_OK) {
                    EG_LOG_INFO("PLC '%s' stats: polls=%llu, success=%llu, errors=%llu, "
                        "latency: min=%lluus, max=%lluus, avg=%lluus",
                        g_config.plc_devices[i].device_id,
                        (unsigned long long)stats.poll_count,
                        (unsigned long long)stats.success_count,
                        (unsigned long long)stats.error_count,
                        (unsigned long long)stats.min_latency_us,
                        (unsigned long long)stats.max_latency_us,
                        (unsigned long long)stats.avg_latency_us);
                }
            }
        }

        EG_LOG_INFO("=========================");
    }

    EG_LOG_INFO("Performance stats thread stopped");
    return NULL;
}

static void signal_handler(int sig) {
    (void)sig;
    g_running = 0;
    EG_LOG_INFO("Received shutdown signal, exiting...");
}

static rule_result_t rule_action_handler(const char *action,
    const char *params, eg_device_data_t *data, void *user_data) {

    (void)user_data;

    EG_LOG_INFO("Rule action: %s, params: %s", action, params);

    if (strcmp(action, "alarm") == 0 || strcmp(action, "alert") == 0) {
        char level[16] = "warning";
        char message[512] = "";

        if (params && *params) {
            const char *sep = strchr(params, ':');
            if (sep) {
                size_t len = sep - params;
                if (len < sizeof(level)) {
                    strncpy(level, params, len);
                    level[len] = '\0';
                }
                strncpy(message, sep + 1, sizeof(message) - 1);
            } else {
                strncpy(message, params, sizeof(message) - 1);
            }
        }

        if (g_cloud) {
            cloud_manager_queue_alarm(g_cloud, level, message, data);
        }

        if (g_mqtt) {
            eg_message_t msg = {0};
            snprintf(msg.topic, sizeof(msg.topic),
                "alarm/%s/%s", data->device_id, level);
            snprintf((char *)msg.payload, sizeof(msg.payload),
                "{\"level\":\"%s\",\"message\":\"%s\"}", level, message);
            msg.payload_len = strlen((char *)msg.payload);
            mqtt_broker_publish(g_mqtt, &msg);
        }

    } else if (strcmp(action, "publish") == 0) {
        if (g_mqtt && params) {
            eg_message_t msg = {0};
            const char *sep = strchr(params, ':');
            if (sep) {
                size_t len = sep - params;
                if (len < sizeof(msg.topic)) {
                    strncpy(msg.topic, params, len);
                    msg.topic[len] = '\0';
                }
                const char *payload = sep + 1;
                strncpy((char *)msg.payload, payload, EG_MAX_PAYLOAD_LEN - 1);
                msg.payload_len = strlen((char *)msg.payload);
                mqtt_broker_publish(g_mqtt, &msg);
            }
        }
    } else if (strcmp(action, "log") == 0) {
        if (params) {
            EG_LOG_INFO("[Rule] %s", params);
        }
    } else {
        EG_LOG_WARN("Unknown action: %s", action);
    }

    return RULE_RESULT_OK;
}

static void on_plc_data(eg_device_data_t *data, void *user_data) {
    (void)user_data;

    if (g_rules) {
        rule_engine_process(g_rules, data, rule_action_handler, NULL);
    }

    if (g_cloud) {
        cloud_manager_queue_data(g_cloud, data);
    }

    if (g_mqtt) {
        char *json = device_data_to_json(data);
        if (json) {
            eg_message_t msg = {0};
            snprintf(msg.topic, sizeof(msg.topic),
                "telemetry/%s", data->device_id);
            strncpy((char *)msg.payload, json, EG_MAX_PAYLOAD_LEN - 1);
            msg.payload_len = strlen((char *)msg.payload);
            mqtt_broker_publish(g_mqtt, &msg);
            free(json);
        }
    }
}

static void on_mqtt_message(eg_message_t *msg, void *user_data) {
    (void)user_data;
    EG_LOG_INFO("MQTT message: %s (%zu bytes)", msg->topic, msg->payload_len);
}

static void print_help(const char *prog) {
    printf("Edge Gateway v%s\n\n", EG_VERSION);
    printf("Usage: %s [options]\n\n", prog);
    printf("Options:\n");
    printf("  -c, --config <file>   Configuration file path\n");
    printf("  -p, --port <port>     MQTT broker port (default: 1883)\n");
    printf("  -d, --daemon          Run as daemon\n");
    printf("  -h, --help            Show this help\n");
    printf("  -v, --version         Show version\n\n");
    printf("Configuration file sections:\n");
    printf("  [gateway]            Gateway settings\n");
    printf("  [cloud]              Cloud IoT Hub settings\n");
    printf("  [plc:<device_id>]    PLC device configuration\n\n");
    printf("Examples:\n");
    printf("  %s -c conf/gateway.conf\n", prog);
    printf("  %s -p 1884\n", prog);
}

int main(int argc, char *argv[]) {
    const char *config_path = NULL;
    int mqtt_port = 0;
    bool daemon_mode = false;

    static struct option long_options[] = {
        {"config",  required_argument, 0, 'c'},
        {"port",    required_argument, 0, 'p'},
        {"daemon",  no_argument,       0, 'd'},
        {"help",    no_argument,       0, 'h'},
        {"version", no_argument,       0, 'v'},
        {0, 0, 0, 0}
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "c:p:dhv", long_options, NULL)) != -1) {
        switch (opt) {
            case 'c': config_path = optarg; break;
            case 'p': mqtt_port = atoi(optarg); break;
            case 'd': daemon_mode = true; break;
            case 'h': print_help(argv[0]); return 0;
            case 'v': printf("Edge Gateway v%s\n", EG_VERSION); return 0;
            default:  print_help(argv[0]); return 1;
        }
    }

    gateway_config_load(config_path, &g_config);

    if (mqtt_port > 0) g_config.gateway.mqtt_port = mqtt_port;
    if (daemon_mode) g_config.gateway.daemon_mode = true;

    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);
    signal(SIGPIPE, SIG_IGN);

    EG_LOG_INFO("Edge Gateway v%s starting...", EG_VERSION);

    g_mqtt = mqtt_broker_create(g_config.gateway.mqtt_port);
    if (!g_mqtt) {
        EG_LOG_ERROR("Failed to create MQTT broker");
        return 1;
    }

    mqtt_broker_configure_buffer(g_mqtt,
        g_config.gateway.mqtt_buffer_pool_size,
        g_config.gateway.mqtt_flush_interval_ms,
        g_config.gateway.mqtt_flush_threshold);
    mqtt_broker_enable_batching(g_mqtt, g_config.gateway.mqtt_batching_enabled);

    mqtt_broker_set_message_callback(g_mqtt, on_mqtt_message, NULL);
    if (mqtt_broker_start(g_mqtt) != EG_OK) {
        EG_LOG_ERROR("Failed to start MQTT broker");
        mqtt_broker_destroy(g_mqtt);
        return 1;
    }

    g_rules = rule_engine_create(g_config.gateway.lua_lib_path);
    if (!g_rules) {
        EG_LOG_ERROR("Failed to create rule engine");
    } else {
        int loaded = rule_engine_load_rules_from_dir(g_rules, g_config.gateway.rules_path);
        EG_LOG_INFO("Loaded %d rules from %s", loaded, g_config.gateway.rules_path);
    }

    g_plc = plc_driver_create();
    if (!g_plc) {
        EG_LOG_ERROR("Failed to create PLC driver");
    } else {
        for (int i = 0; i < g_config.plc_device_count; i++) {
            plc_device_config_t *dev = &g_config.plc_devices[i];
            plc_driver_add_device(g_plc, dev->device_id,
                dev->host, dev->port, dev->slave_id,
                dev->tags, dev->tag_count,
                dev->poll_interval_ms);
        }
        plc_driver_set_data_callback(g_plc, on_plc_data, NULL);
        plc_driver_start(g_plc);
    }

    g_cloud = cloud_manager_create(&g_config.cloud, "data/edge-gateway.db");
    if (!g_cloud) {
        EG_LOG_ERROR("Failed to create cloud manager");
    } else {
        cloud_manager_start(g_cloud);
    }

    g_control = gw_control_server_create();
    if (g_control) {
        gw_control_set_handler(g_control, gw_control_handler, NULL);
        if (gw_control_server_start(g_control, NULL) == EG_OK) {
            EG_LOG_INFO("Control server started on %s", GW_CONTROL_SOCKET);
        } else {
            EG_LOG_WARN("Failed to start control server");
            gw_control_server_destroy(g_control);
            g_control = NULL;
        }
    }

    if (g_config.gateway.enable_performance_stats) {
        if (pthread_create(&g_stats_thread, NULL, stats_thread_func, NULL) != 0) {
            EG_LOG_WARN("Failed to create stats thread");
        }
    }

    EG_LOG_INFO("Edge Gateway started successfully");
    EG_LOG_INFO("MQTT broker on port %d, batching: %s",
        g_config.gateway.mqtt_port,
        g_config.gateway.mqtt_batching_enabled ? "enabled" : "disabled");
    EG_LOG_INFO("Cloud URL: %s", g_config.cloud.url);
    EG_LOG_INFO("Data change detection: %s",
        g_config.gateway.enable_data_change_detection ? "enabled" : "disabled");
    EG_LOG_INFO("Performance stats: %s",
        g_config.gateway.enable_performance_stats ? "enabled" : "disabled");

    while (g_running) {
        sleep(1);

        if (g_cloud && !g_config.gateway.enable_performance_stats) {
            int queue_size = cloud_manager_get_queue_size(g_cloud);
            if (queue_size > 0) {
                EG_LOG_DEBUG("Upload queue size: %d", queue_size);
            }
        }
    }

    EG_LOG_INFO("Shutting down...");

    if (g_control) {
        gw_control_server_stop(g_control);
        gw_control_server_destroy(g_control);
        g_control = NULL;
    }

    if (g_config.gateway.enable_performance_stats) {
        pthread_join(g_stats_thread, NULL);
    }

    if (g_plc) {
        plc_driver_stop(g_plc);
        plc_driver_destroy(g_plc);
    }

    if (g_cloud) {
        cloud_manager_stop(g_cloud);
        cloud_manager_destroy(g_cloud);
    }

    if (g_rules) {
        rule_engine_destroy(g_rules);
    }

    if (g_mqtt) {
        mqtt_broker_stop(g_mqtt);
        mqtt_broker_destroy(g_mqtt);
    }

    EG_LOG_INFO("Edge Gateway stopped");
    return 0;
}
