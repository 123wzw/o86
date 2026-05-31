#include "modbus_tcp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <fcntl.h>

static int set_socket_timeout(int fd, int timeout_ms) {
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) return -1;
    if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) < 0) return -1;
    return 0;
}

static uint16_t modbus_crc16(const uint8_t *data, size_t len) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int j = 0; j < 8; j++) {
            if (crc & 0x0001) {
                crc = (crc >> 1) ^ 0xA001;
            } else {
                crc >>= 1;
            }
        }
    }
    return crc;
}

modbus_client_t *modbus_client_create(const char *host, int port, int slave_id) {
    if (!host) return NULL;

    modbus_client_t *client = calloc(1, sizeof(modbus_client_t));
    if (!client) return NULL;

    strncpy(client->host, host, sizeof(client->host) - 1);
    client->port = port > 0 ? port : MODBUS_TCP_PORT;
    client->slave_id = slave_id;
    client->fd = -1;
    client->transaction_id = 0;
    pthread_mutex_init(&client->lock, NULL);

    return client;
}

void modbus_client_destroy(modbus_client_t *client) {
    if (!client) return;

    modbus_client_disconnect(client);
    pthread_mutex_destroy(&client->lock);
    free(client);
}

int modbus_client_connect(modbus_client_t *client) {
    if (!client) return EG_INVALID;

    pthread_mutex_lock(&client->lock);

    if (client->connected) {
        pthread_mutex_unlock(&client->lock);
        return EG_OK;
    }

    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", client->port);

    if (getaddrinfo(client->host, port_str, &hints, &res) != 0) {
        EG_LOG_ERROR("getaddrinfo() failed for %s:%d", client->host, client->port);
        pthread_mutex_unlock(&client->lock);
        return EG_ERROR;
    }

    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) {
        freeaddrinfo(res);
        pthread_mutex_unlock(&client->lock);
        return EG_ERROR;
    }

    set_socket_timeout(fd, MODBUS_TIMEOUT_MS);

    if (connect(fd, res->ai_addr, res->ai_addrlen) < 0) {
        EG_LOG_ERROR("connect() failed: %s", strerror(errno));
        close(fd);
        freeaddrinfo(res);
        pthread_mutex_unlock(&client->lock);
        return EG_ERROR;
    }

    freeaddrinfo(res);

    client->fd = fd;
    client->connected = true;

    EG_LOG_INFO("Modbus connected to %s:%d (slave: %d)",
        client->host, client->port, client->slave_id);

    pthread_mutex_unlock(&client->lock);
    return EG_OK;
}

void modbus_client_disconnect(modbus_client_t *client) {
    if (!client) return;

    pthread_mutex_lock(&client->lock);
    if (client->fd > 0) {
        close(client->fd);
        client->fd = -1;
    }
    client->connected = false;
    pthread_mutex_unlock(&client->lock);

    EG_LOG_INFO("Modbus disconnected from %s:%d", client->host, client->port);
}

bool modbus_client_is_connected(modbus_client_t *client) {
    return client && client->connected;
}

static int modbus_send_request(modbus_client_t *client, uint8_t *adu, size_t adu_len) {
    ssize_t n = send(client->fd, adu, adu_len, 0);
    if (n != (ssize_t)adu_len) {
        EG_LOG_ERROR("send() failed: %s", strerror(errno));
        client->connected = false;
        return EG_ERROR;
    }
    return EG_OK;
}

static int modbus_recv_response(modbus_client_t *client, uint8_t *buf, size_t buf_size) {
    ssize_t n = recv(client->fd, buf, buf_size, 0);
    if (n <= 0) {
        if (n == 0) {
            EG_LOG_ERROR("Connection closed by peer");
        } else {
            EG_LOG_ERROR("recv() failed: %s", strerror(errno));
        }
        client->connected = false;
        return EG_ERROR;
    }
    return (int)n;
}

int modbus_read_registers(modbus_client_t *client, modbus_function_code_t fc,
    uint16_t start_addr, uint16_t count, uint16_t *values) {

    if (!client || !values || count == 0 || count > 125) return EG_INVALID;

    pthread_mutex_lock(&client->lock);

    if (!client->connected) {
        pthread_mutex_unlock(&client->lock);
        return EG_ERROR;
    }

    uint16_t tid = ++client->transaction_id;

    uint8_t adu[12];
    adu[0] = (tid >> 8) & 0xFF;
    adu[1] = tid & 0xFF;
    adu[2] = 0x00;
    adu[3] = 0x00;
    adu[4] = 0x00;
    adu[5] = 0x06;
    adu[6] = client->slave_id;
    adu[7] = fc;
    adu[8] = (start_addr >> 8) & 0xFF;
    adu[9] = start_addr & 0xFF;
    adu[10] = (count >> 8) & 0xFF;
    adu[11] = count & 0xFF;

    if (modbus_send_request(client, adu, sizeof(adu)) != EG_OK) {
        pthread_mutex_unlock(&client->lock);
        return EG_ERROR;
    }

    uint8_t resp[512];
    int resp_len = modbus_recv_response(client, resp, sizeof(resp));
    if (resp_len < 9) {
        pthread_mutex_unlock(&client->lock);
        return EG_ERROR;
    }

    uint16_t resp_tid = (resp[0] << 8) | resp[1];
    if (resp_tid != tid) {
        EG_LOG_ERROR("Transaction ID mismatch: %d != %d", resp_tid, tid);
        pthread_mutex_unlock(&client->lock);
        return EG_ERROR;
    }

    if (resp[7] & 0x80) {
        EG_LOG_ERROR("Modbus exception: code %d", resp[8]);
        pthread_mutex_unlock(&client->lock);
        return EG_ERROR;
    }

    int byte_count = resp[8];
    int reg_count = byte_count / 2;
    for (int i = 0; i < reg_count && i < (int)count; i++) {
        values[i] = (resp[9 + i * 2] << 8) | resp[10 + i * 2];
    }

    pthread_mutex_unlock(&client->lock);
    return reg_count;
}

int modbus_write_register(modbus_client_t *client, uint16_t addr, uint16_t value) {
    if (!client) return EG_INVALID;

    pthread_mutex_lock(&client->lock);

    if (!client->connected) {
        pthread_mutex_unlock(&client->lock);
        return EG_ERROR;
    }

    uint16_t tid = ++client->transaction_id;

    uint8_t adu[12];
    adu[0] = (tid >> 8) & 0xFF;
    adu[1] = tid & 0xFF;
    adu[2] = 0x00;
    adu[3] = 0x00;
    adu[4] = 0x00;
    adu[5] = 0x06;
    adu[6] = client->slave_id;
    adu[7] = MODBUS_FC_WRITE_SINGLE_REGISTER;
    adu[8] = (addr >> 8) & 0xFF;
    adu[9] = addr & 0xFF;
    adu[10] = (value >> 8) & 0xFF;
    adu[11] = value & 0xFF;

    if (modbus_send_request(client, adu, sizeof(adu)) != EG_OK) {
        pthread_mutex_unlock(&client->lock);
        return EG_ERROR;
    }

    uint8_t resp[12];
    int resp_len = modbus_recv_response(client, resp, sizeof(resp));
    if (resp_len < 12) {
        pthread_mutex_unlock(&client->lock);
        return EG_ERROR;
    }

    pthread_mutex_unlock(&client->lock);
    return EG_OK;
}

int modbus_write_coil(modbus_client_t *client, uint16_t addr, bool value) {
    if (!client) return EG_INVALID;

    pthread_mutex_lock(&client->lock);

    if (!client->connected) {
        pthread_mutex_unlock(&client->lock);
        return EG_ERROR;
    }

    uint16_t tid = ++client->transaction_id;
    uint16_t coil_val = value ? 0xFF00 : 0x0000;

    uint8_t adu[12];
    adu[0] = (tid >> 8) & 0xFF;
    adu[1] = tid & 0xFF;
    adu[2] = 0x00;
    adu[3] = 0x00;
    adu[4] = 0x00;
    adu[5] = 0x06;
    adu[6] = client->slave_id;
    adu[7] = MODBUS_FC_WRITE_SINGLE_COIL;
    adu[8] = (addr >> 8) & 0xFF;
    adu[9] = addr & 0xFF;
    adu[10] = (coil_val >> 8) & 0xFF;
    adu[11] = coil_val & 0xFF;

    if (modbus_send_request(client, adu, sizeof(adu)) != EG_OK) {
        pthread_mutex_unlock(&client->lock);
        return EG_ERROR;
    }

    uint8_t resp[12];
    int resp_len = modbus_recv_response(client, resp, sizeof(resp));
    if (resp_len < 12) {
        pthread_mutex_unlock(&client->lock);
        return EG_ERROR;
    }

    pthread_mutex_unlock(&client->lock);
    return EG_OK;
}

int modbus_convert_value(const uint16_t *regs, int reg_count,
    modbus_data_type_t type, double scale, double offset,
    char *out, size_t out_size) {

    if (!regs || !out) return -1;

    union {
        uint16_t u16[4];
        uint32_t u32;
        int32_t i32;
        float f32;
        double f64;
    } conv;

    double value = 0;
    int i;

    switch (type) {
        case MODBUS_DATA_TYPE_UINT16:
            value = regs[0];
            break;
        case MODBUS_DATA_TYPE_INT16:
            value = (int16_t)regs[0];
            break;
        case MODBUS_DATA_TYPE_UINT32:
            if (reg_count < 2) return -1;
            conv.u16[0] = regs[1];
            conv.u16[1] = regs[0];
            value = conv.u32;
            break;
        case MODBUS_DATA_TYPE_INT32:
            if (reg_count < 2) return -1;
            conv.u16[0] = regs[1];
            conv.u16[1] = regs[0];
            value = conv.i32;
            break;
        case MODBUS_DATA_TYPE_FLOAT32:
            if (reg_count < 2) return -1;
            conv.u16[0] = regs[1];
            conv.u16[1] = regs[0];
            value = conv.f32;
            break;
        case MODBUS_DATA_TYPE_FLOAT64:
            if (reg_count < 4) return -1;
            for (i = 0; i < 4; i++) {
                conv.u16[i] = regs[3 - i];
            }
            value = conv.f64;
            break;
        case MODBUS_DATA_TYPE_COIL:
        case MODBUS_DATA_TYPE_DISCRETE:
            value = (regs[0] & 0x01) ? 1.0 : 0.0;
            break;
        default:
            return -1;
    }

    value = value * scale + offset;

    if (type == MODBUS_DATA_TYPE_COIL || type == MODBUS_DATA_TYPE_DISCRETE) {
        return snprintf(out, out_size, "%s", value > 0.5 ? "true" : "false");
    } else if (value == (int64_t)value) {
        return snprintf(out, out_size, "%lld", (long long)value);
    } else {
        return snprintf(out, out_size, "%.4f", value);
    }
}

int modbus_read_tag(modbus_client_t *client, const modbus_tag_t *tag,
    char *value_buf, size_t value_buf_size) {

    if (!client || !tag || !value_buf) return EG_INVALID;

    if (tag->count == 0) return EG_INVALID;

    uint16_t values[128];
    int nread = modbus_read_registers(client, tag->fc,
        tag->start_addr, tag->count, values);

    if (nread != (int)tag->count) {
        return EG_ERROR;
    }

    int slave_id = tag->slave_id > 0 ? tag->slave_id : client->slave_id;
    (void)slave_id;

    return modbus_convert_value(values, tag->count, tag->data_type,
        tag->scale, tag->offset, value_buf, value_buf_size);
}

int modbus_read_tags(modbus_client_t *client, const modbus_tag_t *tags,
    int tag_count, eg_device_data_t *device_data, const char *device_id) {

    if (!client || !tags || !device_data || tag_count <= 0) return EG_INVALID;

    memset(device_data, 0, sizeof(*device_data));
    strncpy(device_data->device_id, device_id, sizeof(device_data->device_id) - 1);
    device_data->timestamp = eg_get_timestamp_ms();
    device_data->tag_count = 0;

    int success = 0;
    for (int i = 0; i < tag_count && device_data->tag_count < 16; i++) {
        char value[256];
        if (modbus_read_tag(client, &tags[i], value, sizeof(value)) >= 0) {
            strncpy(device_data->tags[device_data->tag_count].name,
                tags[i].name, sizeof(eg_tag_t) - 1);
            strncpy(device_data->tags[device_data->tag_count].value,
                value, sizeof(eg_tag_t) - 1);
            device_data->tag_count++;
            success++;
            EG_LOG_DEBUG("Read tag '%s' = %s", tags[i].name, value);
        } else {
            EG_LOG_WARN("Failed to read tag '%s'", tags[i].name);
        }
    }

    return success;
}
