#include "mqtt_broker.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <fcntl.h>

static int set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static bool topic_matches(const char *filter, const char *topic) {
    while (*filter && *topic) {
        if (*filter == '+') {
            filter++;
            while (*topic && *topic != '/') topic++;
        } else if (*filter == '#') {
            return true;
        } else if (*filter != *topic) {
            return false;
        } else {
            filter++;
            topic++;
        }
    }
    return (*filter == '\0' && *topic == '\0');
}

static void mqtt_broker_add_subscription(mqtt_broker_t *broker,
    mqtt_client_t *client, const char *topic, int qos) {

    pthread_mutex_lock(&broker->lock);

    mqtt_subscription_t *sub = malloc(sizeof(mqtt_subscription_t));
    if (!sub) {
        pthread_mutex_unlock(&broker->lock);
        return;
    }

    strncpy(sub->topic, topic, EG_MAX_TOPIC_LEN - 1);
    sub->topic[EG_MAX_TOPIC_LEN - 1] = '\0';
    sub->qos = qos;
    sub->client = client;
    sub->next = broker->subscriptions;
    broker->subscriptions = sub;

    EG_LOG_INFO("Client '%s' subscribed to '%s' (QoS %d)",
        client->client_id, topic, qos);

    pthread_mutex_unlock(&broker->lock);
}

static void mqtt_broker_deliver_message(mqtt_broker_t *broker, eg_message_t *msg) {
    pthread_mutex_lock(&broker->lock);

    mqtt_subscription_t *sub = broker->subscriptions;
    while (sub) {
        if (topic_matches(sub->topic, msg->topic) && sub->client->connected) {
            uint8_t buf[EG_BUFFER_SIZE + EG_MAX_TOPIC_LEN + 4];
            uint8_t payload[EG_BUFFER_SIZE];
            size_t offset = 0;

            uint16_t topic_len = (uint16_t)strlen(msg->topic);
            payload[offset++] = (topic_len >> 8) & 0xFF;
            payload[offset++] = topic_len & 0xFF;
            memcpy(payload + offset, msg->topic, topic_len);
            offset += topic_len;

            if (msg->qos > 0) {
                payload[offset++] = 0x00;
                payload[offset++] = 0x01;
            }

            if (msg->payload_len > 0 && offset + msg->payload_len < sizeof(payload)) {
                memcpy(payload + offset, msg->payload, msg->payload_len);
                offset += msg->payload_len;
            }

            int pkt_len = mqtt_protocol_build_packet(buf, sizeof(buf),
                MQTT_PUBLISH, (msg->qos << 1) | (msg->retain ? 0x01 : 0),
                payload, offset);

            if (pkt_len > 0) {
                send(sub->client->fd, buf, pkt_len, MSG_NOSIGNAL);
            }
        }
        sub = sub->next;
    }

    pthread_mutex_unlock(&broker->lock);

    if (broker->on_message) {
        broker->on_message(msg, broker->user_data);
    }
}

static void *client_thread(void *arg) {
    mqtt_client_t *client = (mqtt_client_t *)arg;
    mqtt_broker_t *broker = client->broker;
    uint8_t recv_buf[EG_BUFFER_SIZE * 4];
    size_t recv_len = 0;

    EG_LOG_INFO("Client connected from %s:%d",
        inet_ntoa(client->addr.sin_addr), ntohs(client->addr.sin_port));

    while (broker->running && client->connected) {
        fd_set rfds;
        struct timeval tv;

        FD_ZERO(&rfds);
        FD_SET(client->fd, &rfds);
        tv.tv_sec = 1;
        tv.tv_usec = 0;

        int ret = select(client->fd + 1, &rfds, NULL, NULL, &tv);
        if (ret < 0) {
            if (errno == EINTR) continue;
            break;
        } else if (ret == 0) {
            uint64_t now = eg_get_timestamp_ms();
            if (client->keepalive > 0 &&
                now - client->last_activity > (uint64_t)client->keepalive * 1500) {
                EG_LOG_WARN("Client '%s' keepalive timeout", client->client_id);
                break;
            }
            continue;
        }

        ssize_t n = recv(client->fd, recv_buf + recv_len,
            sizeof(recv_buf) - recv_len, 0);
        if (n <= 0) break;

        recv_len += n;
        client->last_activity = eg_get_timestamp_ms();

        while (recv_len >= 2) {
            uint8_t packet_type, flags;
            uint8_t *payload;
            size_t payload_len;

            int parsed = mqtt_protocol_parse_packet(recv_buf, recv_len,
                &packet_type, &flags, &payload, &payload_len);

            if (parsed < 0) break;
            if (parsed > (int)recv_len) break;

            switch (packet_type) {
                case MQTT_CONNECT: {
                    char client_id[64] = {0};
                    char username[64] = {0};
                    char password[64] = {0};
                    uint16_t keepalive;
                    bool clean_session;

                    if (mqtt_protocol_parse_connect(payload, payload_len,
                        client_id, sizeof(client_id),
                        username, sizeof(username),
                        password, sizeof(password),
                        &keepalive, &clean_session) == 0) {

                        strncpy(client->client_id, client_id, sizeof(client->client_id) - 1);
                        strncpy(client->username, username, sizeof(client->username) - 1);
                        strncpy(client->password, password, sizeof(client->password) - 1);
                        client->keepalive = keepalive;
                        client->clean_session = clean_session;

                        uint8_t resp[4];
                        resp[0] = 0x00;
                        resp[1] = 0x00;
                        int pkt_len = mqtt_protocol_build_packet(
                            (uint8_t *)resp, sizeof(resp), MQTT_CONNACK, 0, resp, 2);
                        if (pkt_len > 0) {
                            send(client->fd, resp, pkt_len, MSG_NOSIGNAL);
                        }
                        EG_LOG_INFO("Client '%s' connected (keepalive: %ds)",
                            client_id, keepalive);
                    }
                    break;
                }

                case MQTT_PUBLISH: {
                    char topic[EG_MAX_TOPIC_LEN];
                    uint8_t *msg_payload;
                    size_t msg_len;
                    uint16_t packet_id;
                    int qos = (flags >> 1) & 0x03;
                    bool retain = flags & 0x01;

                    if (mqtt_protocol_parse_publish(payload, payload_len,
                        topic, sizeof(topic), &msg_payload, &msg_len,
                        &packet_id, qos) == 0) {

                        eg_message_t msg = {0};
                        strncpy(msg.topic, topic, EG_MAX_TOPIC_LEN - 1);
                        msg.qos = qos;
                        msg.retain = retain;
                        msg.payload_len = msg_len;
                        if (msg_len > 0 && msg_payload) {
                            memcpy(msg.payload, msg_payload,
                                msg_len < EG_MAX_PAYLOAD_LEN ? msg_len : EG_MAX_PAYLOAD_LEN);
                        }

                        EG_LOG_DEBUG("PUBLISH: %s (%d bytes)", topic, (int)msg_len);
                        mqtt_broker_deliver_message(broker, &msg);

                        if (qos == 1) {
                            uint8_t resp[4];
                            resp[0] = (packet_id >> 8) & 0xFF;
                            resp[1] = packet_id & 0xFF;
                            int pkt_len = mqtt_protocol_build_packet(
                                (uint8_t *)resp, sizeof(resp), MQTT_PUBACK, 0, resp, 2);
                            if (pkt_len > 0) {
                                send(client->fd, resp, pkt_len, MSG_NOSIGNAL);
                            }
                        }
                    }
                    break;
                }

                case MQTT_SUBSCRIBE: {
                    char topic[EG_MAX_TOPIC_LEN];
                    uint16_t packet_id;
                    int qos;

                    if (mqtt_protocol_parse_subscribe(payload, payload_len,
                        &packet_id, topic, sizeof(topic), &qos) == 0) {

                        mqtt_broker_add_subscription(broker, client, topic, qos);

                        uint8_t resp[4];
                        resp[0] = (packet_id >> 8) & 0xFF;
                        resp[1] = packet_id & 0xFF;
                        resp[2] = qos;
                        int pkt_len = mqtt_protocol_build_packet(
                            (uint8_t *)resp, sizeof(resp), MQTT_SUBACK, 0, resp, 3);
                        if (pkt_len > 0) {
                            send(client->fd, resp, pkt_len, MSG_NOSIGNAL);
                        }
                    }
                    break;
                }

                case MQTT_PINGREQ: {
                    uint8_t resp[4];
                    int pkt_len = mqtt_protocol_build_packet(
                        (uint8_t *)resp, sizeof(resp), MQTT_PINGRESP, 0, NULL, 0);
                    if (pkt_len > 0) {
                        send(client->fd, resp, pkt_len, MSG_NOSIGNAL);
                    }
                    break;
                }

                case MQTT_DISCONNECT: {
                    client->connected = false;
                    break;
                }

                default:
                    break;
            }

            memmove(recv_buf, recv_buf + parsed, recv_len - parsed);
            recv_len -= parsed;
        }
    }

    EG_LOG_INFO("Client '%s' disconnected", client->client_id);
    close(client->fd);
    client->fd = -1;
    client->connected = false;

    pthread_mutex_lock(&broker->lock);
    mqtt_subscription_t *sub = broker->subscriptions, *prev = NULL;
    while (sub) {
        if (sub->client == client) {
            if (prev) prev->next = sub->next;
            else broker->subscriptions = sub->next;
            mqtt_subscription_t *tmp = sub;
            sub = sub->next;
            free(tmp);
        } else {
            prev = sub;
            sub = sub->next;
        }
    }
    broker->client_count--;
    pthread_mutex_unlock(&broker->lock);

    return NULL;
}

static void *accept_thread_func(void *arg) {
    mqtt_broker_t *broker = (mqtt_broker_t *)arg;

    while (broker->running) {
        fd_set rfds;
        struct timeval tv;

        FD_ZERO(&rfds);
        FD_SET(broker->listen_fd, &rfds);
        tv.tv_sec = 1;
        tv.tv_usec = 0;

        int ret = select(broker->listen_fd + 1, &rfds, NULL, NULL, &tv);
        if (ret < 0) {
            if (errno == EINTR) continue;
            break;
        } else if (ret == 0) {
            continue;
        }

        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);
        int client_fd = accept(broker->listen_fd,
            (struct sockaddr *)&client_addr, &client_len);

        if (client_fd < 0) continue;

        pthread_mutex_lock(&broker->lock);
        if (broker->client_count >= MQTT_MAX_CLIENTS) {
            close(client_fd);
            pthread_mutex_unlock(&broker->lock);
            EG_LOG_WARN("Max clients reached, rejecting connection");
            continue;
        }

        mqtt_client_t *client = NULL;
        for (int i = 0; i < MQTT_MAX_CLIENTS; i++) {
            if (!broker->clients[i].connected) {
                client = &broker->clients[i];
                break;
            }
        }

        if (!client) {
            close(client_fd);
            pthread_mutex_unlock(&broker->lock);
            continue;
        }

        memset(client, 0, sizeof(mqtt_client_t));
        client->fd = client_fd;
        client->addr = client_addr;
        client->connected = true;
        client->broker = broker;
        client->last_activity = eg_get_timestamp_ms();
        broker->client_count++;

        if (pthread_create(&client->thread, NULL, client_thread, client) != 0) {
            close(client_fd);
            client->connected = false;
            broker->client_count--;
            pthread_mutex_unlock(&broker->lock);
            continue;
        }

        pthread_detach(client->thread);
        pthread_mutex_unlock(&broker->lock);
    }

    return NULL;
}

static void *mqtt_buffer_flush_thread(void *arg);

mqtt_broker_t *mqtt_broker_create(int port) {
    mqtt_broker_t *broker = calloc(1, sizeof(mqtt_broker_t));
    if (!broker) return NULL;

    broker->port = port > 0 ? port : MQTT_PORT;
    broker->listen_fd = -1;
    pthread_mutex_init(&broker->lock, NULL);

    broker->buffer_pool = mqtt_buffer_pool_create(
        MQTT_BUFFER_POOL_SIZE,
        MQTT_BUFFER_FLUSH_INTERVAL_MS,
        MQTT_BUFFER_FLUSH_THRESHOLD
    );
    if (broker->buffer_pool) {
        broker->buffer_pool->broker = broker;
    }

    return broker;
}

void mqtt_broker_destroy(mqtt_broker_t *broker) {
    if (!broker) return;

    mqtt_broker_stop(broker);

    if (broker->buffer_pool) {
        mqtt_buffer_pool_destroy(broker->buffer_pool);
        broker->buffer_pool = NULL;
    }

    pthread_mutex_lock(&broker->lock);
    mqtt_subscription_t *sub = broker->subscriptions;
    while (sub) {
        mqtt_subscription_t *next = sub->next;
        free(sub);
        sub = next;
    }
    pthread_mutex_unlock(&broker->lock);

    pthread_mutex_destroy(&broker->lock);
    free(broker);
}

int mqtt_broker_start(mqtt_broker_t *broker) {
    if (!broker) return EG_INVALID;

    broker->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (broker->listen_fd < 0) {
        EG_LOG_ERROR("socket() failed: %s", strerror(errno));
        return EG_ERROR;
    }

    int opt = 1;
    setsockopt(broker->listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(broker->port);

    if (bind(broker->listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        EG_LOG_ERROR("bind() failed: %s", strerror(errno));
        close(broker->listen_fd);
        broker->listen_fd = -1;
        return EG_ERROR;
    }

    if (listen(broker->listen_fd, 10) < 0) {
        EG_LOG_ERROR("listen() failed: %s", strerror(errno));
        close(broker->listen_fd);
        broker->listen_fd = -1;
        return EG_ERROR;
    }

    set_nonblocking(broker->listen_fd);

    broker->running = true;

    if (broker->buffer_pool && broker->buffer_pool->use_batching) {
        if (pthread_create(&broker->buffer_pool->flush_thread, NULL,
            mqtt_buffer_flush_thread, broker->buffer_pool) != 0) {
            EG_LOG_ERROR("Failed to create buffer flush thread");
        }
    }

    if (pthread_create(&broker->accept_thread, NULL, accept_thread_func, broker) != 0) {
        EG_LOG_ERROR("pthread_create() failed");
        close(broker->listen_fd);
        broker->listen_fd = -1;
        broker->running = false;
        return EG_ERROR;
    }

    EG_LOG_INFO("MQTT Broker started on port %d, batching: %s",
        broker->port,
        (broker->buffer_pool && broker->buffer_pool->use_batching) ? "enabled" : "disabled");
    return EG_OK;
}

void mqtt_broker_stop(mqtt_broker_t *broker) {
    if (!broker) return;

    broker->running = false;

    if (broker->buffer_pool) {
        pthread_mutex_lock(&broker->buffer_pool->lock);
        pthread_cond_signal(&broker->buffer_pool->cond);
        pthread_mutex_unlock(&broker->buffer_pool->lock);
    }

    for (int i = 0; i < MQTT_MAX_CLIENTS; i++) {
        if (broker->clients[i].connected && broker->clients[i].fd > 0) {
            close(broker->clients[i].fd);
        }
    }

    if (broker->listen_fd > 0) {
        close(broker->listen_fd);
        broker->listen_fd = -1;
    }

    if (broker->buffer_pool && broker->buffer_pool->use_batching) {
        pthread_join(broker->buffer_pool->flush_thread, NULL);
        mqtt_buffer_pool_flush(broker->buffer_pool);
    }

    EG_LOG_INFO("MQTT Broker stopped");
}

int mqtt_broker_publish(mqtt_broker_t *broker, eg_message_t *msg) {
    if (!broker || !msg) return EG_INVALID;

    if (broker->buffer_pool && broker->buffer_pool->use_batching) {
        return mqtt_buffer_pool_enqueue(broker->buffer_pool, msg);
    }

    mqtt_broker_deliver_message(broker, msg);
    return EG_OK;
}

void mqtt_broker_set_message_callback(mqtt_broker_t *broker,
    void (*cb)(eg_message_t *msg, void *user_data), void *user_data) {

    if (!broker) return;
    broker->on_message = cb;
    broker->user_data = user_data;
}

void mqtt_broker_enable_batching(mqtt_broker_t *broker, bool enable) {
    if (!broker || !broker->buffer_pool) return;
    broker->buffer_pool->use_batching = enable;
    EG_LOG_INFO("MQTT batching %s", enable ? "enabled" : "disabled");
}

int mqtt_broker_get_buffer_queue_size(mqtt_broker_t *broker) {
    if (!broker || !broker->buffer_pool) return 0;
    return mqtt_buffer_pool_get_queue_size(broker->buffer_pool);
}

int mqtt_broker_configure_buffer(mqtt_broker_t *broker, int pool_size,
    int flush_interval_ms, int flush_threshold) {

    if (!broker || !broker->buffer_pool) return EG_INVALID;

    pthread_mutex_lock(&broker->buffer_pool->lock);

    if (pool_size > 0 && pool_size != broker->buffer_pool->pool_size) {
        mqtt_buffer_pool_t *old_pool = broker->buffer_pool;
        mqtt_buffer_pool_t *new_pool = mqtt_buffer_pool_create(
            pool_size,
            flush_interval_ms > 0 ? flush_interval_ms : old_pool->flush_interval_ms,
            flush_threshold > 0 ? flush_threshold : old_pool->flush_threshold
        );

        if (new_pool) {
            new_pool->use_batching = old_pool->use_batching;
            new_pool->broker = broker;

            mqtt_buffer_entry_t *entry = old_pool->queue_head;
            while (entry) {
                mqtt_buffer_pool_enqueue(new_pool, &entry->msg);
                entry = entry->next;
            }

            mqtt_buffer_pool_destroy(old_pool);
            broker->buffer_pool = new_pool;
        } else {
            pthread_mutex_unlock(&broker->buffer_pool->lock);
            return EG_ERROR;
        }
    } else {
        if (flush_interval_ms > 0) {
            broker->buffer_pool->flush_interval_ms = flush_interval_ms;
        }
        if (flush_threshold > 0) {
            broker->buffer_pool->flush_threshold = flush_threshold;
        }
    }

    pthread_mutex_unlock(&broker->buffer_pool->lock);

    EG_LOG_INFO("MQTT buffer configured: size=%d, interval=%dms, threshold=%d",
        broker->buffer_pool->pool_size,
        broker->buffer_pool->flush_interval_ms,
        broker->buffer_pool->flush_threshold);

    return EG_OK;
}

mqtt_buffer_pool_t *mqtt_buffer_pool_create(int pool_size, int flush_interval_ms,
    int flush_threshold) {

    mqtt_buffer_pool_t *pool = calloc(1, sizeof(mqtt_buffer_pool_t));
    if (!pool) return NULL;

    pool->pool_size = pool_size > 0 ? pool_size : MQTT_BUFFER_POOL_SIZE;
    pool->flush_interval_ms = flush_interval_ms > 0 ? flush_interval_ms : MQTT_BUFFER_FLUSH_INTERVAL_MS;
    pool->flush_threshold = flush_threshold > 0 ? flush_threshold : MQTT_BUFFER_FLUSH_THRESHOLD;
    pool->use_batching = true;

    pool->entries = calloc(pool->pool_size, sizeof(mqtt_buffer_entry_t));
    if (!pool->entries) {
        free(pool);
        return NULL;
    }

    for (int i = 0; i < pool->pool_size - 1; i++) {
        pool->entries[i].next = &pool->entries[i + 1];
    }
    pool->entries[pool->pool_size - 1].next = NULL;
    pool->free_list = &pool->entries[0];

    pthread_mutex_init(&pool->lock, NULL);
    pthread_cond_init(&pool->cond, NULL);

    return pool;
}

void mqtt_buffer_pool_destroy(mqtt_buffer_pool_t *pool) {
    if (!pool) return;

    pthread_mutex_destroy(&pool->lock);
    pthread_cond_destroy(&pool->cond);

    if (pool->entries) {
        free(pool->entries);
    }
    free(pool);
}

int mqtt_buffer_pool_enqueue(mqtt_buffer_pool_t *pool, eg_message_t *msg) {
    if (!pool || !msg) return EG_INVALID;

    pthread_mutex_lock(&pool->lock);

    if (!pool->free_list) {
        mqtt_buffer_entry_t *oldest = pool->queue_head;
        if (oldest) {
            pool->queue_head = oldest->next;
            if (!pool->queue_head) pool->queue_tail = NULL;
            pool->queue_size--;
            oldest->next = pool->free_list;
            pool->free_list = oldest;
            EG_LOG_WARN("MQTT buffer pool full, dropping oldest message");
        } else {
            pthread_mutex_unlock(&pool->lock);
            return EG_NOMEM;
        }
    }

    mqtt_buffer_entry_t *entry = pool->free_list;
    pool->free_list = entry->next;

    memcpy(&entry->msg, msg, sizeof(eg_message_t));
    entry->next = NULL;

    if (pool->queue_tail) {
        pool->queue_tail->next = entry;
    } else {
        pool->queue_head = entry;
    }
    pool->queue_tail = entry;
    pool->queue_size++;

    if (pool->queue_size >= pool->flush_threshold) {
        pthread_cond_signal(&pool->cond);
    }

    pthread_mutex_unlock(&pool->lock);
    return EG_OK;
}

int mqtt_buffer_pool_flush(mqtt_buffer_pool_t *pool) {
    if (!pool || !pool->broker) return EG_INVALID;

    mqtt_buffer_entry_t *batch_head = NULL;
    mqtt_buffer_entry_t *batch_tail = NULL;
    int batch_size = 0;

    pthread_mutex_lock(&pool->lock);

    if (pool->queue_size > 0) {
        batch_head = pool->queue_head;
        batch_tail = pool->queue_tail;
        batch_size = pool->queue_size;

        pool->queue_head = NULL;
        pool->queue_tail = NULL;
        pool->queue_size = 0;
    }

    pthread_mutex_unlock(&pool->lock);

    if (batch_size == 0) return EG_OK;

    mqtt_buffer_entry_t *entry = batch_head;
    while (entry) {
        mqtt_broker_deliver_message(pool->broker, &entry->msg);
        entry = entry->next;
    }

    pthread_mutex_lock(&pool->lock);
    if (batch_tail) {
        batch_tail->next = pool->free_list;
        pool->free_list = batch_head;
    }
    pool->last_flush = eg_get_timestamp_ms();
    pthread_mutex_unlock(&pool->lock);

    return batch_size;
}

int mqtt_buffer_pool_get_queue_size(mqtt_buffer_pool_t *pool) {
    if (!pool) return 0;
    pthread_mutex_lock(&pool->lock);
    int size = pool->queue_size;
    pthread_mutex_unlock(&pool->lock);
    return size;
}

static void *mqtt_buffer_flush_thread(void *arg) {
    mqtt_buffer_pool_t *pool = (mqtt_buffer_pool_t *)arg;
    mqtt_broker_t *broker = pool->broker;

    EG_LOG_INFO("MQTT buffer flush thread started (interval=%dms, threshold=%d)",
        pool->flush_interval_ms, pool->flush_threshold);

    while (broker->running && pool->use_batching) {
        pthread_mutex_lock(&pool->lock);

        uint64_t now = eg_get_timestamp_ms();
        uint64_t elapsed = now - pool->last_flush;
        int wait_time = pool->flush_interval_ms;

        if (pool->queue_size >= pool->flush_threshold || elapsed >= (uint64_t)pool->flush_interval_ms) {
            pthread_mutex_unlock(&pool->lock);
            mqtt_buffer_pool_flush(pool);
            continue;
        }

        if (elapsed < (uint64_t)pool->flush_interval_ms) {
            wait_time = pool->flush_interval_ms - (int)elapsed;
        }

        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += wait_time / 1000;
        ts.tv_nsec += (wait_time % 1000) * 1000000;
        if (ts.tv_nsec >= 1000000000) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000;
        }

        pthread_cond_timedwait(&pool->cond, &pool->lock, &ts);
        pthread_mutex_unlock(&pool->lock);
    }

    EG_LOG_INFO("MQTT buffer flush thread stopped");
    return NULL;
}
