#ifndef EDGE_GATEWAY_DATA_STORE_H
#define EDGE_GATEWAY_DATA_STORE_H

#include "common.h"
#include <sqlite3.h>
#include <stdint.h>
#include <stdbool.h>

#define DATA_STORE_DEFAULT_PATH "data/edge-gateway.db"
#define DATA_STORE_MAX_RETRY_COUNT 3
#define DATA_STORE_BATCH_SIZE 100

typedef enum {
    DATA_TYPE_TELEMETRY = 0,
    DATA_TYPE_ALARM = 1,
} data_type_t;

typedef enum {
    UPLOAD_STATUS_PENDING = 0,
    UPLOAD_STATUS_UPLOADING = 1,
    UPLOAD_STATUS_SUCCESS = 2,
    UPLOAD_STATUS_FAILED = 3,
} upload_status_t;

typedef struct data_store data_store_t;

data_store_t *data_store_create(const char *db_path);
void data_store_destroy(data_store_t *store);

int data_store_open(data_store_t *store);
void data_store_close(data_store_t *store);

int data_store_save_telemetry(data_store_t *store, eg_device_data_t *data);
int data_store_save_alarm(data_store_t *store, const char *level, 
    const char *message, eg_device_data_t *data);

int data_store_get_pending_count(data_store_t *store);
int data_store_get_oldest_pending(data_store_t *store, 
    eg_device_data_t *data_array, int max_count, 
    bool *is_alarm, int64_t *row_ids);

int data_store_mark_uploaded(data_store_t *store, int64_t *row_ids, int count);
int data_store_mark_failed(data_store_t *store, int64_t *row_ids, int count);

int data_store_cleanup_old(data_store_t *store, int max_age_days);
int data_store_get_total_count(data_store_t *store);

int data_store_begin_transaction(data_store_t *store);
int data_store_commit_transaction(data_store_t *store);
int data_store_rollback_transaction(data_store_t *store);

#endif
