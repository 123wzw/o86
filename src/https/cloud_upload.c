#include "cloud_manager.h"
#include "https_client.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <time.h>

#define NETWORK_CHECK_INTERVAL_MS 5000
#define MAX_PERSISTENT_BATCH 50
#define PERSISTENT_RETRY_INTERVAL_MS 2000

typedef struct upload_queue_item {
    eg_device_data_t data;
    struct upload_queue_item *next;
    bool is_alarm;
    char alarm_level[16];
    char alarm_message[512];
} upload_queue_item_t;

typedef struct cloud_manager {
    cloud_uploader_t *uploader;
    data_store_t *data_store;

    upload_queue_item_t *queue_head;
    upload_queue_item_t *queue_tail;
    int queue_size;
    int max_queue_size;

    bool running;
    bool online;
    uint64_t last_network_check;

    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t cond;
} cloud_manager_t;

static cloud_manager_t *g_manager = NULL;

cloud_manager_t *cloud_manager_create(https_config_t *config, const char *db_path) {
    cloud_manager_t *mgr = calloc(1, sizeof(cloud_manager_t));
    if (!mgr) return NULL;

    mgr->uploader = cloud_uploader_create(config);
    if (!mgr->uploader) {
        free(mgr);
        return NULL;
    }

    mgr->data_store = data_store_create(db_path);
    if (!mgr->data_store) {
        cloud_uploader_destroy(mgr->uploader);
        free(mgr);
        return NULL;
    }

    mgr->max_queue_size = 1000;
    mgr->online = true;
    pthread_mutex_init(&mgr->lock, NULL);
    pthread_cond_init(&mgr->cond, NULL);

    g_manager = mgr;
    return mgr;
}

void cloud_manager_destroy(cloud_manager_t *mgr) {
    if (!mgr) return;

    cloud_manager_stop(mgr);

    pthread_mutex_lock(&mgr->lock);
    upload_queue_item_t *item = mgr->queue_head;
    while (item) {
        upload_queue_item_t *next = item->next;
        free(item);
        item = next;
    }
    mgr->queue_head = NULL;
    mgr->queue_tail = NULL;
    pthread_mutex_unlock(&mgr->lock);

    if (mgr->data_store) {
        data_store_close(mgr->data_store);
        data_store_destroy(mgr->data_store);
    }

    cloud_uploader_destroy(mgr->uploader);
    pthread_mutex_destroy(&mgr->lock);
    pthread_cond_destroy(&mgr->cond);
    free(mgr);

    if (g_manager == mgr) g_manager = NULL;
}

static void cloud_manager_enqueue(cloud_manager_t *mgr,
    eg_device_data_t *data, bool is_alarm,
    const char *alarm_level, const char *alarm_message) {

    pthread_mutex_lock(&mgr->lock);

    if (mgr->online && mgr->queue_size < mgr->max_queue_size) {
        upload_queue_item_t *item = calloc(1, sizeof(upload_queue_item_t));
        if (!item) {
            pthread_mutex_unlock(&mgr->lock);
            return;
        }

        memcpy(&item->data, data, sizeof(eg_device_data_t));
        item->is_alarm = is_alarm;
        if (is_alarm && alarm_level && alarm_message) {
            strncpy(item->alarm_level, alarm_level, sizeof(item->alarm_level) - 1);
            strncpy(item->alarm_message, alarm_message, sizeof(item->alarm_message) - 1);
        }

        if (mgr->queue_tail) {
            mgr->queue_tail->next = item;
        } else {
            mgr->queue_head = item;
        }
        mgr->queue_tail = item;
        mgr->queue_size++;

        pthread_cond_signal(&mgr->cond);
        pthread_mutex_unlock(&mgr->lock);
    } else {
        pthread_mutex_unlock(&mgr->lock);

        if (is_alarm) {
            data_store_save_alarm(mgr->data_store, alarm_level, alarm_message, data);
        } else {
            data_store_save_telemetry(mgr->data_store, data);
        }

        if (!mgr->online) {
            EG_LOG_DEBUG("Network offline, data saved to local store");
        }
    }
}

void cloud_manager_queue_data(cloud_manager_t *mgr, eg_device_data_t *data) {
    if (!mgr || !data) return;
    cloud_manager_enqueue(mgr, data, false, NULL, NULL);
}

void cloud_manager_queue_alarm(cloud_manager_t *mgr,
    const char *level, const char *message, eg_device_data_t *data) {

    if (!mgr || !level || !message) return;

    eg_device_data_t dummy = {0};
    if (!data) {
        data = &dummy;
        strncpy(data->device_id, "system", sizeof(data->device_id) - 1);
        data->timestamp = eg_get_timestamp_ms();
    }

    cloud_manager_enqueue(mgr, data, true, level, message);
}

static bool check_network_connectivity(cloud_manager_t *mgr) {
    https_response_t resp;
    memset(&resp, 0, sizeof(resp));

    int ret = https_get(mgr->uploader, "/api/health", &resp);
    bool online = (ret == EG_OK && resp.status_code >= 200 && resp.status_code < 300);

    https_response_free(&resp);
    return online;
}

static int upload_persistent_batch(cloud_manager_t *mgr) {
    eg_device_data_t data_array[MAX_PERSISTENT_BATCH];
    bool is_alarm[MAX_PERSISTENT_BATCH];
    int64_t row_ids[MAX_PERSISTENT_BATCH];

    int count = data_store_get_oldest_pending(mgr->data_store,
        data_array, MAX_PERSISTENT_BATCH, is_alarm, row_ids);

    if (count <= 0) return 0;

    int telemetry_count = 0;
    int alarm_count = 0;
    eg_device_data_t telemetry_batch[MAX_PERSISTENT_BATCH];
    const char *alarm_levels[MAX_PERSISTENT_BATCH];
    const char *alarm_messages[MAX_PERSISTENT_BATCH];
    eg_device_data_t alarm_data[MAX_PERSISTENT_BATCH];

    for (int i = 0; i < count; i++) {
        if (is_alarm[i]) {
            alarm_levels[alarm_count] = "warning";
            alarm_messages[alarm_count] = "persisted alarm";
            alarm_data[alarm_count] = data_array[i];
            alarm_count++;
        } else {
            telemetry_batch[telemetry_count++] = data_array[i];
        }
    }

    int ret = EG_OK;

    if (telemetry_count > 0) {
        ret = cloud_upload_batch(mgr->uploader, telemetry_batch, telemetry_count);
    }

    if (ret == EG_OK && alarm_count > 0) {
        ret = cloud_upload_alarms_batch(mgr->uploader,
            alarm_levels, alarm_messages, alarm_data, alarm_count);
    }

    if (ret == EG_OK) {
        data_store_mark_uploaded(mgr->data_store, row_ids, count);
        EG_LOG_INFO("Uploaded %d persisted records", count);
    } else {
        data_store_mark_failed(mgr->data_store, row_ids, count);
    }

    return ret == EG_OK ? count : -1;
}

static void *cloud_upload_thread(void *arg) {
    cloud_manager_t *mgr = (cloud_manager_t *)arg;

    data_store_open(mgr->data_store);

    int persistent_count = data_store_get_pending_count(mgr->data_store);
    if (persistent_count > 0) {
        EG_LOG_INFO("Found %d persisted records waiting for upload", persistent_count);
    }

    EG_LOG_INFO("Cloud upload thread started (batch mode, max=%d, interval=%dms)",
        CLOUD_MAX_BATCH_SIZE, CLOUD_BATCH_FLUSH_INTERVAL_MS);

    while (mgr->running) {
        pthread_mutex_lock(&mgr->lock);

        uint64_t now = eg_get_timestamp_ms();

        if (now - mgr->last_network_check >= NETWORK_CHECK_INTERVAL_MS) {
            mgr->last_network_check = now;
            bool was_online = mgr->online;
            pthread_mutex_unlock(&mgr->lock);

            mgr->online = check_network_connectivity(mgr);

            if (mgr->online && !was_online) {
                EG_LOG_INFO("Network connectivity restored, starting backfill upload");
            } else if (!mgr->online && was_online) {
                EG_LOG_WARN("Network connectivity lost, switching to local storage");
            }

            pthread_mutex_lock(&mgr->lock);
        }

        if (!mgr->online) {
            upload_queue_item_t *item = mgr->queue_head;
            while (item) {
                upload_queue_item_t *next = item->next;
                if (item->is_alarm) {
                    data_store_save_alarm(mgr->data_store,
                        item->alarm_level, item->alarm_message, &item->data);
                } else {
                    data_store_save_telemetry(mgr->data_store, &item->data);
                }
                free(item);
                item = next;
            }
            mgr->queue_head = NULL;
            mgr->queue_tail = NULL;
            mgr->queue_size = 0;

            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += 2;
            pthread_cond_timedwait(&mgr->cond, &mgr->lock, &ts);
            pthread_mutex_unlock(&mgr->lock);
            continue;
        }

        if (!mgr->queue_head && data_store_get_pending_count(mgr->data_store) == 0) {
            pthread_cond_wait(&mgr->cond, &mgr->lock);
        }

        if (!mgr->running) {
            pthread_mutex_unlock(&mgr->lock);
            break;
        }

        upload_queue_item_t *items[CLOUD_MAX_BATCH_SIZE];
        int telemetry_count = 0;
        int alarm_count = 0;
        int total_count = 0;

        upload_queue_item_t *item = mgr->queue_head;
        while (item && total_count < CLOUD_MAX_BATCH_SIZE) {
            items[total_count++] = item;
            if (item->is_alarm) {
                alarm_count++;
            } else {
                telemetry_count++;
            }
            item = item->next;
        }

        if (total_count > 0 && total_count < CLOUD_MAX_BATCH_SIZE) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += CLOUD_BATCH_FLUSH_INTERVAL_MS * 1000000;
            if (ts.tv_nsec >= 1000000000) {
                ts.tv_sec++;
                ts.tv_nsec -= 1000000000;
            }
            pthread_cond_timedwait(&mgr->cond, &mgr->lock, &ts);

            if (!mgr->running) {
                pthread_mutex_unlock(&mgr->lock);
                break;
            }

            item = mgr->queue_head;
            total_count = 0;
            telemetry_count = 0;
            alarm_count = 0;
            while (item && total_count < CLOUD_MAX_BATCH_SIZE) {
                items[total_count++] = item;
                if (item->is_alarm) {
                    alarm_count++;
                } else {
                    telemetry_count++;
                }
                item = item->next;
            }
        }

        mgr->queue_head = item;
        if (!mgr->queue_head) {
            mgr->queue_tail = NULL;
        }
        mgr->queue_size -= total_count;

        pthread_mutex_unlock(&mgr->lock);

        if (total_count == 0) {
            if (data_store_get_pending_count(mgr->data_store) > 0) {
                upload_persistent_batch(mgr);
            }
            continue;
        }

        int ret = EG_OK;

        if (telemetry_count > 0) {
            eg_device_data_t telemetry_batch[CLOUD_MAX_BATCH_SIZE];
            int idx = 0;
            for (int i = 0; i < total_count; i++) {
                if (!items[i]->is_alarm) {
                    telemetry_batch[idx++] = items[i]->data;
                }
            }

            ret = cloud_upload_batch(mgr->uploader, telemetry_batch, telemetry_count);
            if (ret == EG_OK) {
                EG_LOG_DEBUG("Batch uploaded %d telemetry items", telemetry_count);
            }
        }

        if (ret == EG_OK && alarm_count > 0) {
            const char *alarm_levels[CLOUD_MAX_BATCH_SIZE];
            const char *alarm_messages[CLOUD_MAX_BATCH_SIZE];
            eg_device_data_t alarm_data[CLOUD_MAX_BATCH_SIZE];
            int idx = 0;
            for (int i = 0; i < total_count; i++) {
                if (items[i]->is_alarm) {
                    alarm_levels[idx] = items[i]->alarm_level;
                    alarm_messages[idx] = items[i]->alarm_message;
                    alarm_data[idx] = items[i]->data;
                    idx++;
                }
            }

            ret = cloud_upload_alarms_batch(mgr->uploader,
                alarm_levels, alarm_messages, alarm_data, alarm_count);
            if (ret == EG_OK) {
                EG_LOG_DEBUG("Batch uploaded %d alarm items", alarm_count);
            }
        }

        if (ret != EG_OK) {
            EG_LOG_WARN("Batch upload failed, saving to local storage");
            mgr->online = false;

            for (int i = 0; i < total_count; i++) {
                if (items[i]->is_alarm) {
                    data_store_save_alarm(mgr->data_store,
                        items[i]->alarm_level, items[i]->alarm_message, &items[i]->data);
                } else {
                    data_store_save_telemetry(mgr->data_store, &items[i]->data);
                }
                free(items[i]);
            }
        } else {
            for (int i = 0; i < total_count; i++) {
                free(items[i]);
            }

            if (data_store_get_pending_count(mgr->data_store) > 0) {
                upload_persistent_batch(mgr);
            }
        }
    }

    EG_LOG_INFO("Cloud upload thread stopped");
    return NULL;
}

int cloud_manager_start(cloud_manager_t *mgr) {
    if (!mgr) return EG_INVALID;

    mgr->running = true;
    mgr->last_network_check = 0;

    if (pthread_create(&mgr->thread, NULL, cloud_upload_thread, mgr) != 0) {
        EG_LOG_ERROR("Failed to create cloud upload thread");
        mgr->running = false;
        return EG_ERROR;
    }

    return EG_OK;
}

void cloud_manager_stop(cloud_manager_t *mgr) {
    if (!mgr) return;

    mgr->running = false;

    pthread_mutex_lock(&mgr->lock);
    pthread_cond_signal(&mgr->cond);
    pthread_mutex_unlock(&mgr->lock);

    pthread_join(mgr->thread, NULL);
}

int cloud_manager_get_queue_size(cloud_manager_t *mgr) {
    if (!mgr) return 0;
    pthread_mutex_lock(&mgr->lock);
    int size = mgr->queue_size;
    pthread_mutex_unlock(&mgr->lock);
    return size;
}

int cloud_manager_get_persistent_count(cloud_manager_t *mgr) {
    if (!mgr || !mgr->data_store) return 0;
    return data_store_get_pending_count(mgr->data_store);
}

bool cloud_manager_is_online(cloud_manager_t *mgr) {
    if (!mgr) return false;
    pthread_mutex_lock(&mgr->lock);
    bool online = mgr->online;
    pthread_mutex_unlock(&mgr->lock);
    return online;
}

void cloud_manager_force_reconnect(cloud_manager_t *mgr) {
    if (!mgr) return;
    pthread_mutex_lock(&mgr->lock);
    mgr->online = true;
    mgr->last_network_check = 0;
    pthread_cond_signal(&mgr->cond);
    pthread_mutex_unlock(&mgr->lock);
}
