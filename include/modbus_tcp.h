#ifndef EDGE_GATEWAY_MODBUS_TCP_H
#define EDGE_GATEWAY_MODBUS_TCP_H

#include "common.h"

#define MODBUS_TCP_PORT 502
#define MODBUS_MAX_DATA 256
#define MODBUS_TIMEOUT_MS 3000

typedef enum {
    MODBUS_FC_READ_COILS = 0x01,
    MODBUS_FC_READ_DISCRETE_INPUTS = 0x02,
    MODBUS_FC_READ_HOLDING_REGISTERS = 0x03,
    MODBUS_FC_READ_INPUT_REGISTERS = 0x04,
    MODBUS_FC_WRITE_SINGLE_COIL = 0x05,
    MODBUS_FC_WRITE_SINGLE_REGISTER = 0x06,
    MODBUS_FC_WRITE_MULTIPLE_COILS = 0x0F,
    MODBUS_FC_WRITE_MULTIPLE_REGISTERS = 0x10,
} modbus_function_code_t;

typedef enum {
    MODBUS_DATA_TYPE_UINT16,
    MODBUS_DATA_TYPE_INT16,
    MODBUS_DATA_TYPE_UINT32,
    MODBUS_DATA_TYPE_INT32,
    MODBUS_DATA_TYPE_FLOAT32,
    MODBUS_DATA_TYPE_FLOAT64,
    MODBUS_DATA_TYPE_COIL,
    MODBUS_DATA_TYPE_DISCRETE,
} modbus_data_type_t;

typedef struct {
    char name[64];
    modbus_function_code_t fc;
    uint16_t start_addr;
    uint16_t count;
    modbus_data_type_t data_type;
    int slave_id;
    double scale;
    double offset;
} modbus_tag_t;

typedef struct modbus_client {
    int fd;
    char host[128];
    int port;
    int slave_id;
    uint16_t transaction_id;
    bool connected;
    pthread_mutex_t lock;
} modbus_client_t;

modbus_client_t *modbus_client_create(const char *host, int port, int slave_id);
void modbus_client_destroy(modbus_client_t *client);

int modbus_client_connect(modbus_client_t *client);
void modbus_client_disconnect(modbus_client_t *client);
bool modbus_client_is_connected(modbus_client_t *client);

int modbus_read_registers(modbus_client_t *client, modbus_function_code_t fc,
    uint16_t start_addr, uint16_t count, uint16_t *values);

int modbus_write_register(modbus_client_t *client, uint16_t addr, uint16_t value);
int modbus_write_coil(modbus_client_t *client, uint16_t addr, bool value);

int modbus_read_tag(modbus_client_t *client, const modbus_tag_t *tag,
    char *value_buf, size_t value_buf_size);

int modbus_read_tags(modbus_client_t *client, const modbus_tag_t *tags,
    int tag_count, eg_device_data_t *device_data, const char *device_id);

int modbus_convert_value(const uint16_t *regs, int reg_count,
    modbus_data_type_t type, double scale, double offset,
    char *out, size_t out_size);

#endif
