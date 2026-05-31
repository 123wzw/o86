#ifndef EDGE_GATEWAY_MQTT_BROKER_H
#define EDGE_GATEWAY_MQTT_BROKER_H

#include "common.h"
#include <pthread.h>
#include <netinet/in.h>

#define MQTT_PORT 1883
#define MQTT_MAX_CLIENTS EG_MAX_CLIENTS
#define MQTT_KEEPALIVE 60

#define MQTT_BUFFER_POOL_SIZE 512
#define MQTT_BUFFER_FLUSH_INTERVAL_MS 50
#define MQTT_BUFFER_FLUSH_THRESHOLD 32

typedef enum {
    MQTT_CONNECT = 1,
    MQTT_CONNACK = 2,
    MQTT_PUBLISH = 3,
    MQTT_PUBACK = 4,
    MQTT_PUBREC = 5,
    MQTT_PUBREL = 6,
    MQTT_PUBCOMP = 7,
    MQTT_SUBSCRIBE = 8,
    MQTT_SUBACK = 9,
    MQTT_UNSUBSCRIBE = 10,
    MQTT_UNSUBACK = 11,
    MQTT_PINGREQ = 12,
    MQTT_PINGRESP = 13,
    MQTT_DISCONNECT = 14,
} mqtt_packet_type_t;

typedef struct mqtt_client {
    int fd;
    char client_id[64];
    char username[64];
    char password[64];
    struct sockaddr_in addr;
    bool connected;
    bool clean_session;
    uint16_t keepalive;
    uint64_t last_activity;
    pthread_t thread;
    struct mqtt_broker *broker;
} mqtt_client_t;

typedef struct mqtt_subscription {
    char topic[EG_MAX_TOPIC_LEN];
    int qos;
    mqtt_client_t *client;
    struct mqtt_subscription *next;
} mqtt_subscription_t;

typedef struct mqtt_buffer_entry {
    eg_message_t msg;
    struct mqtt_buffer_entry *next;
} mqtt_buffer_entry_t;

typedef struct mqtt_buffer_pool {
    mqtt_buffer_entry_t *entries;
    mqtt_buffer_entry_t *free_list;
    mqtt_buffer_entry_t *queue_head;
    mqtt_buffer_entry_t *queue_tail;
    int queue_size;
    int pool_size;
    bool use_batching;
    int flush_interval_ms;
    int flush_threshold;
    uint64_t last_flush;
    pthread_t flush_thread;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    struct mqtt_broker *broker;
} mqtt_buffer_pool_t;

typedef struct mqtt_broker {
    int listen_fd;
    int port;
    bool running;
    pthread_t accept_thread;
    mqtt_client_t clients[MQTT_MAX_CLIENTS];
    int client_count;
    mqtt_subscription_t *subscriptions;
    pthread_mutex_t lock;
    void *user_data;
    void (*on_message)(eg_message_t *msg, void *user_data);
    mqtt_buffer_pool_t *buffer_pool;
} mqtt_broker_t;

mqtt_broker_t *mqtt_broker_create(int port);
void mqtt_broker_destroy(mqtt_broker_t *broker);
int mqtt_broker_start(mqtt_broker_t *broker);
void mqtt_broker_stop(mqtt_broker_t *broker);
int mqtt_broker_publish(mqtt_broker_t *broker, eg_message_t *msg);
void mqtt_broker_set_message_callback(mqtt_broker_t *broker,
    void (*cb)(eg_message_t *msg, void *user_data), void *user_data);

int mqtt_protocol_parse_packet(const uint8_t *data, size_t len,
    uint8_t *packet_type, uint8_t *flags, uint8_t **payload, size_t *payload_len);
int mqtt_protocol_build_packet(uint8_t *buf, size_t buf_size,
    uint8_t packet_type, uint8_t flags, const uint8_t *payload, size_t payload_len);

mqtt_buffer_pool_t *mqtt_buffer_pool_create(int pool_size, int flush_interval_ms,
    int flush_threshold);
void mqtt_buffer_pool_destroy(mqtt_buffer_pool_t *pool);
int mqtt_buffer_pool_enqueue(mqtt_buffer_pool_t *pool, eg_message_t *msg);
int mqtt_buffer_pool_flush(mqtt_buffer_pool_t *pool);
int mqtt_buffer_pool_get_queue_size(mqtt_buffer_pool_t *pool);

void mqtt_broker_enable_batching(mqtt_broker_t *broker, bool enable);
int mqtt_broker_get_buffer_queue_size(mqtt_broker_t *broker);
int mqtt_broker_configure_buffer(mqtt_broker_t *broker, int pool_size,
    int flush_interval_ms, int flush_threshold);

#endif
