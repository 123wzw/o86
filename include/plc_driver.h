#ifndef EDGE_GATEWAY_PLC_DRIVER_H
#define EDGE_GATEWAY_PLC_DRIVER_H

#include "common.h"
#include "modbus_tcp.h"

#define PLC_MAX_BATCH_SIZE 16

typedef struct plc_driver plc_driver_t;

typedef struct {
    uint64_t poll_count;
    uint64_t success_count;
    uint64_t error_count;
    uint64_t min_latency_us;
    uint64_t max_latency_us;
    uint64_t avg_latency_us;
    uint64_t total_latency_us;
} plc_stats_t;

plc_driver_t *plc_driver_create(void);
void plc_driver_destroy(plc_driver_t *driver);

int plc_driver_add_device(plc_driver_t *driver, const char *device_id,
    const char *host, int port, int slave_id,
    const modbus_tag_t *tags, int tag_count,
    int poll_interval_ms);

int plc_driver_start(plc_driver_t *driver);
void plc_driver_stop(plc_driver_t *driver);

void plc_driver_set_data_callback(plc_driver_t *driver,
    void (*on_data)(eg_device_data_t *data, void *user_data), void *user_data);

int plc_driver_get_stats(plc_driver_t *driver, const char *device_id, plc_stats_t *stats);

#endif
