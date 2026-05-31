#ifndef EDGE_GATEWAY_RULE_ENGINE_H
#define EDGE_GATEWAY_RULE_ENGINE_H

#include "common.h"
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>

typedef struct rule_engine rule_engine_t;

typedef enum {
    RULE_RESULT_OK = 0,
    RULE_RESULT_SKIP = 1,
    RULE_RESULT_ERROR = -1,
} rule_result_t;

typedef struct {
    char rule_id[64];
    char description[256];
    char script_path[512];
    bool enabled;
    int priority;
} rule_info_t;

typedef rule_result_t (*rule_action_cb_t)(const char *action,
    const char *params, eg_device_data_t *data, void *user_data);

rule_engine_t *rule_engine_create(const char *lua_lib_path);
void rule_engine_destroy(rule_engine_t *engine);

int rule_engine_load_rule(rule_engine_t *engine, const char *rule_id,
    const char *script_path, const char *description, int priority);

int rule_engine_load_rules_from_dir(rule_engine_t *engine, const char *rules_dir);

int rule_engine_unload_rule(rule_engine_t *engine, const char *rule_id);

rule_result_t rule_engine_process(rule_engine_t *engine,
    eg_device_data_t *data, rule_action_cb_t action_cb, void *user_data);

int rule_engine_get_rule_count(rule_engine_t *engine);

int rule_engine_get_rules(rule_engine_t *engine, rule_info_t *rules, int max_rules);

int rule_engine_test_script(rule_engine_t *engine, const char *script_path,
    eg_device_data_t *test_data, char *error_buf, size_t error_buf_size);

lua_State *rule_engine_get_lua_state(rule_engine_t *engine);

typedef void (*rule_change_cb_t)(const char *rule_id, bool added, bool removed, void *user_data);

void rule_engine_set_watch_path(rule_engine_t *engine, const char *watch_path);
int rule_engine_check_file_changes(rule_engine_t *engine);
void rule_engine_set_change_callback(rule_engine_t *engine, rule_change_cb_t cb, void *user_data);
int rule_engine_reload_rule(rule_engine_t *engine, const char *rule_id);
int rule_engine_reload_all(rule_engine_t *engine);

#endif
