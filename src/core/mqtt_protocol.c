#include "mqtt_broker.h"
#include <string.h>
#include <stdlib.h>

static int mqtt_decode_length(const uint8_t *data, size_t len, int *multiplier, int *value) {
    *multiplier = 1;
    *value = 0;
    int offset = 0;
    uint8_t byte;

    do {
        if (offset >= (int)len) return -1;
        byte = data[offset++];
        *value += (byte & 0x7F) * *multiplier;
        *multiplier *= 128;
        if (*multiplier > 128 * 128 * 128) return -1;
    } while ((byte & 0x80) != 0);

    return offset;
}

static int mqtt_encode_length(uint8_t *buf, size_t buf_size, size_t length) {
    int offset = 0;
    uint8_t byte;

    if (buf_size < 1) return -1;

    do {
        byte = length % 128;
        length = length / 128;
        if (length > 0) byte |= 0x80;
        buf[offset++] = byte;
    } while (length > 0 && offset < (int)buf_size);

    return offset;
}

int mqtt_protocol_parse_packet(const uint8_t *data, size_t len,
    uint8_t *packet_type, uint8_t *flags, uint8_t **payload, size_t *payload_len) {

    if (len < 2) return -1;

    *packet_type = (data[0] >> 4) & 0x0F;
    *flags = data[0] & 0x0F;

    int multiplier, remaining_len;
    int len_bytes = mqtt_decode_length(data + 1, len - 1, &multiplier, &remaining_len);
    if (len_bytes < 0) return -1;

    size_t header_len = 1 + len_bytes;
    if (len < header_len + (size_t)remaining_len) return -1;

    *payload_len = remaining_len;
    *payload = (uint8_t *)(data + header_len);

    return (int)(header_len + remaining_len);
}

int mqtt_protocol_build_packet(uint8_t *buf, size_t buf_size,
    uint8_t packet_type, uint8_t flags, const uint8_t *payload, size_t payload_len) {

    if (buf_size < 2) return -1;

    buf[0] = ((packet_type & 0x0F) << 4) | (flags & 0x0F);

    int len_bytes = mqtt_encode_length(buf + 1, buf_size - 1, payload_len);
    if (len_bytes < 0) return -1;

    size_t header_len = 1 + len_bytes;
    if (buf_size < header_len + payload_len) return -1;

    if (payload_len > 0 && payload) {
        memcpy(buf + header_len, payload, payload_len);
    }

    return (int)(header_len + payload_len);
}

int mqtt_protocol_parse_connect(const uint8_t *payload, size_t len,
    char *client_id, size_t client_id_size,
    char *username, size_t username_size,
    char *password, size_t password_size,
    uint16_t *keepalive, bool *clean_session) {

    if (len < 10) return -1;

    uint16_t proto_len = (payload[0] << 8) | payload[1];
    if (proto_len != 4) return -1;
    if (memcmp(payload + 2, "MQTT", 4) != 0) return -1;

    uint8_t connect_flags = payload[7];
    *clean_session = (connect_flags >> 1) & 0x01;
    bool has_username = (connect_flags >> 7) & 0x01;
    bool has_password = (connect_flags >> 6) & 0x01;

    *keepalive = (payload[8] << 8) | payload[9];

    size_t offset = 10;

    if (offset + 2 > len) return -1;
    uint16_t client_id_len = (payload[offset] << 8) | payload[offset + 1];
    offset += 2;

    if (offset + client_id_len > len) return -1;
    if (client_id_len >= client_id_size) return -1;
    memcpy(client_id, payload + offset, client_id_len);
    client_id[client_id_len] = '\0';
    offset += client_id_len;

    if (has_username && offset + 2 <= len) {
        uint16_t username_len = (payload[offset] << 8) | payload[offset + 1];
        offset += 2;
        if (offset + username_len <= len && username_len < username_size) {
            memcpy(username, payload + offset, username_len);
            username[username_len] = '\0';
            offset += username_len;
        }
    } else {
        username[0] = '\0';
    }

    if (has_password && offset + 2 <= len) {
        uint16_t password_len = (payload[offset] << 8) | payload[offset + 1];
        offset += 2;
        if (offset + password_len <= len && password_len < password_size) {
            memcpy(password, payload + offset, password_len);
            password[password_len] = '\0';
            offset += password_len;
        }
    } else {
        password[0] = '\0';
    }

    return 0;
}

int mqtt_protocol_parse_publish(const uint8_t *payload, size_t len,
    char *topic, size_t topic_size,
    uint8_t **msg_payload, size_t *msg_len,
    uint16_t *packet_id, int qos) {

    size_t offset = 0;

    if (offset + 2 > len) return -1;
    uint16_t topic_len = (payload[offset] << 8) | payload[offset + 1];
    offset += 2;

    if (offset + topic_len > len) return -1;
    if (topic_len >= topic_size) return -1;
    memcpy(topic, payload + offset, topic_len);
    topic[topic_len] = '\0';
    offset += topic_len;

    if (qos > 0) {
        if (offset + 2 > len) return -1;
        *packet_id = (payload[offset] << 8) | payload[offset + 1];
        offset += 2;
    } else {
        *packet_id = 0;
    }

    *msg_payload = (uint8_t *)(payload + offset);
    *msg_len = len - offset;

    return 0;
}

int mqtt_protocol_parse_subscribe(const uint8_t *payload, size_t len,
    uint16_t *packet_id, char *topic, size_t topic_size, int *qos) {

    if (len < 4) return -1;

    *packet_id = (payload[0] << 8) | payload[1];

    size_t offset = 2;
    uint16_t topic_len = (payload[offset] << 8) | payload[offset + 1];
    offset += 2;

    if (offset + topic_len + 1 > len) return -1;
    if (topic_len >= topic_size) return -1;
    memcpy(topic, payload + offset, topic_len);
    topic[topic_len] = '\0';
    offset += topic_len;

    *qos = payload[offset] & 0x03;

    return 0;
}
