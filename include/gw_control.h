#ifndef EDGE_GATEWAY_CONTROL_H
#define EDGE_GATEWAY_CONTROL_H

#include "common.h"

#define GW_CONTROL_SOCKET "/tmp/edge-gateway.sock"
#define GW_CONTROL_PID_FILE "/var/run/edge-gateway.pid"

typedef enum {
    GW_CMD_RELOAD_ALL = 1,
    GW_CMD_RELOAD_RULE = 2,
    GW_CMD_STATUS = 3,
    GW_CMD_STOP = 4,
    GW_CMD_CHECK_NETWORK = 5,
    GW_CMD_CLEANUP_STORAGE = 6,
} gw_control_cmd_t;

typedef struct {
    int cmd;
    char rule_id[64];
    int arg1;
    char reserved[256];
} gw_control_request_t;

typedef struct {
    int status;
    char message[256];
    int rule_count;
    int pending_data_count;
    bool network_online;
    char reserved[128];
} gw_control_response_t;

typedef struct gw_control_server gw_control_server_t;

gw_control_server_t *gw_control_server_create(void);
void gw_control_server_destroy(gw_control_server_t *server);

int gw_control_server_start(gw_control_server_t *server, void *gateway_ctx);
void gw_control_server_stop(gw_control_server_t *server);

int gw_control_send_command(gw_control_request_t *req, gw_control_response_t *resp);

typedef int (*gw_control_handler_t)(int cmd, const char *rule_id,
    gw_control_response_t *resp, void *user_data);

void gw_control_set_handler(gw_control_server_t *server,
    gw_control_handler_t handler, void *user_data);

#endif
