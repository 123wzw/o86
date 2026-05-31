#ifndef EDGE_GATEWAY_HTTPS_CLIENT_H
#define EDGE_GATEWAY_HTTPS_CLIENT_H

#include "common.h"
#include <curl/curl.h>

typedef struct {
    char url[1024];
    char auth_token[512];
    char device_id[128];
    bool verify_peer;
    bool verify_host;
    long timeout_ms;
    char ca_cert_path[512];
    char client_cert_path[512];
    char client_key_path[512];
} https_config_t;

typedef struct {
    int status_code;
    char *body;
    size_t body_len;
    size_t body_size;
    char error[256];
} https_response_t;

typedef struct cloud_uploader {
    https_config_t config;
    CURL *curl;
    bool initialized;
    pthread_mutex_t lock;
    char last_error[512];
} cloud_uploader_t;

cloud_uploader_t *cloud_uploader_create(https_config_t *config);
void cloud_uploader_destroy(cloud_uploader_t *uploader);

int https_post_json(cloud_uploader_t *uploader, const char *path,
    const char *json_body, https_response_t *response);

int https_get(cloud_uploader_t *uploader, const char *path,
    https_response_t *response);

#define CLOUD_MAX_BATCH_SIZE 50
#define CLOUD_BATCH_FLUSH_INTERVAL_MS 200

int cloud_upload_device_data(cloud_uploader_t *uploader,
    eg_device_data_t *data);

int cloud_upload_alarm(cloud_uploader_t *uploader,
    const char *level, const char *message, eg_device_data_t *data);

int cloud_upload_batch(cloud_uploader_t *uploader,
    eg_device_data_t *data_array, int data_count);

int cloud_upload_alarms_batch(cloud_uploader_t *uploader,
    const char **levels, const char **messages,
    eg_device_data_t *data_array, int count);

void https_response_free(https_response_t *resp);

char *device_data_to_json(eg_device_data_t *data);
char *device_data_batch_to_json(eg_device_data_t *data_array, int count);

#endif
