#ifndef EDGE_GATEWAY_COMMON_H
#define EDGE_GATEWAY_COMMON_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define EG_VERSION "1.0.0"
#define EG_MAX_TOPIC_LEN 256
#define EG_MAX_PAYLOAD_LEN 4096
#define EG_MAX_CLIENTS 64
#define EG_BUFFER_SIZE 1024

typedef struct {
    char topic[EG_MAX_TOPIC_LEN];
    uint8_t payload[EG_MAX_PAYLOAD_LEN];
    size_t payload_len;
    int qos;
    bool retain;
} eg_message_t;

typedef struct {
    char name[64];
    char value[256];
} eg_tag_t;

typedef struct {
    char device_id[64];
    eg_tag_t tags[16];
    int tag_count;
    uint64_t timestamp;
} eg_device_data_t;

typedef enum {
    EG_OK = 0,
    EG_ERROR = -1,
    EG_TIMEOUT = -2,
    EG_INVALID = -3,
    EG_NOMEM = -4,
} eg_status_t;

void eg_log(const char *level, const char *fmt, ...);
#define EG_LOG_INFO(...)  eg_log("INFO",  __VA_ARGS__)
#define EG_LOG_WARN(...)  eg_log("WARN",  __VA_ARGS__)
#define EG_LOG_ERROR(...) eg_log("ERROR", __VA_ARGS__)
#define EG_LOG_DEBUG(...) eg_log("DEBUG", __VA_ARGS__)

uint64_t eg_get_timestamp_ms(void);

#endif
