CC ?= gcc
AR ?= ar
STRIP ?= strip

TARGET_ARCH ?= $(shell uname -m)
ifeq ($(TARGET_ARCH),armv7l)
    CROSS_COMPILE ?= arm-linux-gnueabihf-
    CC = $(CROSS_COMPILE)gcc
    AR = $(CROSS_COMPILE)ar
    STRIP = $(CROSS_COMPILE)strip
endif

CFLAGS ?= -O2 -Wall -Wextra -fPIC
CFLAGS += -I./include -D_GNU_SOURCE
LDFLAGS ?=

LUA_INC ?= /usr/include/lua5.3
LUA_LIB ?= -llua5.3 -lm

CURL_INC ?=
CURL_LIB ?= -lcurl -lssl -lcrypto

SQLITE_INC ?=
SQLITE_LIB ?= -lsqlite3

BUILD_DIR ?= build
BIN_DIR ?= bin
LIB_DIR ?= lib

CORE_SRC = src/core/mqtt_broker.c src/core/mqtt_protocol.c src/core/utils.c src/core/gateway_config.c src/core/data_store.c src/core/gw_control.c
LUA_SRC = src/lua/rule_engine.c src/lua/lua_binding.c
MODBUS_SRC = src/modbus/modbus_tcp.c src/modbus/plc_driver.c
HTTPS_SRC = src/https/https_client.c src/https/cloud_upload.c
CLI_SRC = src/cli/rule_cli.c src/cli/main.c

CORE_OBJ = $(CORE_SRC:%.c=$(BUILD_DIR)/%.o)
LUA_OBJ = $(LUA_SRC:%.c=$(BUILD_DIR)/%.o)
MODBUS_OBJ = $(MODBUS_SRC:%.c=$(BUILD_DIR)/%.o)
HTTPS_OBJ = $(HTTPS_SRC:%.c=$(BUILD_DIR)/%.o)
CLI_OBJ = $(CLI_SRC:%.c=$(BUILD_DIR)/%.o)

ALL_OBJ = $(CORE_OBJ) $(LUA_OBJ) $(MODBUS_OBJ) $(HTTPS_OBJ)

LIB_EDGEGW = $(LIB_DIR)/libedgegw.a
BIN_GATEWAY = $(BIN_DIR)/edge-gateway
BIN_RULECLI = $(BIN_DIR)/rule-cli

.PHONY: all clean gateway cli install uninstall help

all: gateway cli

gateway: $(LIB_EDGEGW) $(BIN_GATEWAY)

cli: $(LIB_EDGEGW) $(BIN_RULECLI)

$(LIB_EDGEGW): $(ALL_OBJ)
	@mkdir -p $(LIB_DIR)
	$(AR) rcs $@ $(ALL_OBJ)

$(BIN_GATEWAY): src/core/main.c $(LIB_EDGEGW)
	@mkdir -p $(BIN_DIR)
	$(CC) $(CFLAGS) -I$(LUA_INC) -I$(SQLITE_INC) $< -o $@ $(LIB_EDGEGW) $(LUA_LIB) $(CURL_LIB) $(SQLITE_LIB) $(LDFLAGS)
	@if [ "$(TARGET_ARCH)" != "$(shell uname -m)" ]; then \
		$(STRIP) $@; \
	fi

$(BIN_RULECLI): $(CLI_OBJ) $(LIB_EDGEGW)
	@mkdir -p $(BIN_DIR)
	$(CC) $(CFLAGS) -I$(LUA_INC) -I$(SQLITE_INC) $(CLI_OBJ) -o $@ $(LIB_EDGEGW) $(LUA_LIB) $(CURL_LIB) $(SQLITE_LIB) $(LDFLAGS)

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I$(LUA_INC) $(CURL_INC) $(SQLITE_INC) -c $< -o $@

clean:
	rm -rf $(BUILD_DIR) $(BIN_DIR) $(LIB_DIR)

install: gateway cli
	install -d $(DESTDIR)/usr/bin
	install -m 755 $(BIN_GATEWAY) $(DESTDIR)/usr/bin/
	install -m 755 $(BIN_RULECLI) $(DESTDIR)/usr/bin/
	install -d $(DESTDIR)/etc/edge-gateway
	install -m 644 conf/gateway.conf $(DESTDIR)/etc/edge-gateway/
	install -d $(DESTDIR)/usr/share/edge-gateway/lua
	cp -r lua/* $(DESTDIR)/usr/share/edge-gateway/lua/

uninstall:
	rm -f $(DESTDIR)/usr/bin/edge-gateway
	rm -f $(DESTDIR)/usr/bin/rule-cli
	rm -rf $(DESTDIR)/etc/edge-gateway
	rm -rf $(DESTDIR)/usr/share/edge-gateway

help:
	@echo "Edge Gateway Build System"
	@echo "========================"
	@echo "Targets:"
	@echo "  all       - Build gateway and CLI (default)"
	@echo "  gateway   - Build edge-gateway daemon"
	@echo "  cli       - Build rule-cli tool"
	@echo "  clean     - Clean build artifacts"
	@echo "  install   - Install to system"
	@echo ""
	@echo "Cross-compile for ARM:"
	@echo "  make TARGET_ARCH=armv7l"
	@echo ""
	@echo "Debug build:"
	@echo "  make CFLAGS=\"-g -O0 -Wall -DDEBUG\""
