#include "plc_driver.h"
#include "modbus_tcp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct plc_device {
    char device_id[64];
    modbus_client_t *modbus;
    modbus_tag_t *tags;
    int tag_count;
    int poll_interval_ms;
    uint64_t last_poll;
    eg_device_data_t last_data;
    bool has_last_data;
    plc_stats_t stats;
    struct plc_device *next;
} plc_device_t;

typedef struct plc_driver {
    plc_device_t *devices;
    int device_count;
    bool running;
    pthread_t poll_thread;
    void (*on_data)(eg_device_data_t *data, void *user_data);
    void *user_data;
    pthread_mutex_t lock;
} plc_driver_t;

plc_driver_t *plc_driver_create(void) {
    plc_driver_t *driver = calloc(1, sizeof(plc_driver_t));
    if (!driver) return NULL;
    pthread_mutex_init(&driver->lock, NULL);
    return driver;
}

void plc_driver_destroy(plc_driver_t *driver) {
    if (!driver) return;

    plc_driver_stop(driver);

    plc_device_t *dev = driver->devices;
    while (dev) {
        plc_device_t *next = dev->next;
        if (dev->modbus) modbus_client_destroy(dev->modbus);
        if (dev->tags) free(dev->tags);
        free(dev);
        dev = next;
    }

    pthread_mutex_destroy(&driver->lock);
    free(driver);
}

int plc_driver_add_device(plc_driver_t *driver, const char *device_id,
    const char *host, int port, int slave_id,
    const modbus_tag_t *tags, int tag_count,
    int poll_interval_ms) {

    if (!driver || !device_id || !host || !tags || tag_count <= 0) return EG_INVALID;

    plc_device_t *dev = calloc(1, sizeof(plc_device_t));
    if (!dev) return EG_NOMEM;

    strncpy(dev->device_id, device_id, sizeof(dev->device_id) - 1);
    dev->poll_interval_ms = poll_interval_ms > 0 ? poll_interval_ms : 1000;
    dev->has_last_data = false;
    memset(&dev->stats, 0, sizeof(dev->stats));
    dev->stats.min_latency_us = UINT64_MAX;

    dev->modbus = modbus_client_create(host, port, slave_id);
    if (!dev->modbus) {
        free(dev);
        return EG_ERROR;
    }

    dev->tags = malloc(tag_count * sizeof(modbus_tag_t));
    if (!dev->tags) {
        modbus_client_destroy(dev->modbus);
        free(dev);
        return EG_NOMEM;
    }
    memcpy(dev->tags, tags, tag_count * sizeof(modbus_tag_t));
    dev->tag_count = tag_count;

    pthread_mutex_lock(&driver->lock);
    dev->next = driver->devices;
    driver->devices = dev;
    driver->device_count++;
    pthread_mutex_unlock(&driver->lock);

    EG_LOG_INFO("Added PLC device '%s' at %s:%d, %d tags, interval %dms",
        device_id, host, port, tag_count, poll_interval_ms);

    return EG_OK;
}

static uint64_t get_timestamp_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + (uint64_t)ts.tv_nsec / 1000;
}

static bool plc_data_changed(eg_device_data_t *a, eg_device_data_t *b) {
    if (!a || !b) return true;
    if (a->tag_count != b->tag_count) return true;

    for (int i = 0; i < a->tag_count; i++) {
        if (strcmp(a->tags[i].value, b->tags[i].value) != 0) return true;
    }
    return false;
}

static void *poll_thread_func(void *arg) {
    plc_driver_t *driver = (plc_driver_t *)arg;

    EG_LOG_INFO("PLC poll thread started (high precision mode)");

    while (driver->running) {
        pthread_mutex_lock(&driver->lock);
        plc_device_t *dev = driver->devices;
        pthread_mutex_unlock(&driver->lock);

        uint64_t now_ms = eg_get_timestamp_ms();
        uint64_t now_us = get_timestamp_us();
        uint64_t min_next_interval_ms = UINT64_MAX;

        while (dev) {
            uint64_t elapsed = now_ms - dev->last_poll;

            if (elapsed >= (uint64_t)dev->poll_interval_ms) {
                dev->last_poll = now_ms;
                dev->stats.poll_count++;

                if (!modbus_client_is_connected(dev->modbus)) {
                    if (modbus_client_connect(dev->modbus) != EG_OK) {
                        EG_LOG_WARN("Failed to connect to PLC '%s'", dev->device_id);
                        dev->stats.error_count++;
                        dev = dev->next;
                        continue;
                    }
                }

                uint64_t start_us = get_timestamp_us();

                eg_device_data_t data;
                int nread = modbus_read_tags(dev->modbus, dev->tags,
                    dev->tag_count, &data, dev->device_id);

                uint64_t latency_us = get_timestamp_us() - start_us;

                dev->stats.total_latency_us += latency_us;
                if (latency_us < dev->stats.min_latency_us) {
                    dev->stats.min_latency_us = latency_us;
                }
                if (latency_us > dev->stats.max_latency_us) {
                    dev->stats.max_latency_us = latency_us;
                }
                dev->stats.avg_latency_us = dev->stats.total_latency_us / dev->stats.poll_count;

                if (nread > 0) {
                    dev->stats.success_count++;

                    if (!dev->has_last_data || plc_data_changed(&data, &dev->last_data)) {
                        if (driver->on_data) {
                            driver->on_data(&data, driver->user_data);
                        }
                        memcpy(&dev->last_data, &data, sizeof(eg_device_data_t));
                        dev->has_last_data = true;
                    }
                } else {
                    EG_LOG_WARN("Failed to read tags from PLC '%s'", dev->device_id);
                    dev->stats.error_count++;
                    modbus_client_disconnect(dev->modbus);
                }
            } else {
                uint64_t remaining = (uint64_t)dev->poll_interval_ms - elapsed;
                if (remaining < min_next_interval_ms) {
                    min_next_interval_ms = remaining;
                }
            }

            dev = dev->next;
        }

        if (min_next_interval_ms == UINT64_MAX) {
            min_next_interval_ms = 10;
        }

        if (min_next_interval_ms > 0) {
            struct timespec ts;
            ts.tv_sec = min_next_interval_ms / 1000;
            ts.tv_nsec = (min_next_interval_ms % 1000) * 1000000;
            nanosleep(&ts, NULL);
        } else {
            sched_yield();
        }
    }

    EG_LOG_INFO("PLC poll thread stopped");
    return NULL;
}

int plc_driver_get_stats(plc_driver_t *driver, const char *device_id, plc_stats_t *stats) {
    if (!driver || !device_id || !stats) return EG_INVALID;

    pthread_mutex_lock(&driver->lock);
    plc_device_t *dev = driver->devices;
    while (dev) {
        if (strcmp(dev->device_id, device_id) == 0) {
            memcpy(stats, &dev->stats, sizeof(plc_stats_t));
            pthread_mutex_unlock(&driver->lock);
            return EG_OK;
        }
        dev = dev->next;
    }
    pthread_mutex_unlock(&driver->lock);
    return EG_ERROR;
}

int plc_driver_start(plc_driver_t *driver) {
    if (!driver) return EG_INVALID;

    driver->running = true;
    if (pthread_create(&driver->poll_thread, NULL, poll_thread_func, driver) != 0) {
        driver->running = false;
        return EG_ERROR;
    }

    EG_LOG_INFO("PLC driver started with %d devices", driver->device_count);
    return EG_OK;
}

void plc_driver_stop(plc_driver_t *driver) {
    if (!driver) return;

    driver->running = false;

    pthread_mutex_lock(&driver->lock);
    plc_device_t *dev = driver->devices;
    while (dev) {
        modbus_client_disconnect(dev->modbus);
        dev = dev->next;
    }
    pthread_mutex_unlock(&driver->lock);

    EG_LOG_INFO("PLC driver stopped");
}

void plc_driver_set_data_callback(plc_driver_t *driver,
    void (*cb)(eg_device_data_t *data, void *user_data), void *user_data) {

    if (!driver) return;
    driver->on_data = cb;
    driver->user_data = user_data;
}
