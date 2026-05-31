#ifndef EDGE_GATEWAY_CLOUD_MANAGER_H
#define EDGE_GATEWAY_CLOUD_MANAGER_H

#include "common.h"
#include "https_client.h"
#include "data_store.h"

typedef struct cloud_manager cloud_manager_t;

cloud_manager_t *cloud_manager_create(https_config_t *config, const char *db_path);
void cloud_manager_destroy(cloud_manager_t *mgr);

int cloud_manager_start(cloud_manager_t *mgr);
void cloud_manager_stop(cloud_manager_t *mgr);

void cloud_manager_queue_data(cloud_manager_t *mgr, eg_device_data_t *data);

void cloud_manager_queue_alarm(cloud_manager_t *mgr,
    const char *level, const char *message, eg_device_data_t *data);

int cloud_manager_get_queue_size(cloud_manager_t *mgr);
int cloud_manager_get_persistent_count(cloud_manager_t *mgr);

bool cloud_manager_is_online(cloud_manager_t *mgr);
void cloud_manager_force_reconnect(cloud_manager_t *mgr);

#endif
