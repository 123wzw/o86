#include "rule_engine.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>

typedef struct loaded_rule {
    rule_info_t info;
    lua_State *L;
    int process_func_ref;
    eg_device_data_t last_data;
    bool has_last_data;
    struct loaded_rule *next;
} loaded_rule_t;

typedef struct rule_file_info {
    char rule_id[64];
    char path[512];
    uint64_t mtime;
    struct rule_file_info *next;
} rule_file_info_t;

struct rule_engine {
    char lua_lib_path[512];
    loaded_rule_t *rules;
    int rule_count;
    lua_binding_ctx_t binding_ctx;

    rule_file_info_t *watched_files;
    char watch_path[512];
    rule_change_cb_t change_cb;
    void *change_cb_data;
    pthread_mutex_t watch_lock;
    pthread_mutex_t lock;
};

rule_engine_t *rule_engine_create(const char *lua_lib_path) {
    rule_engine_t *engine = calloc(1, sizeof(rule_engine_t));
    if (!engine) return NULL;

    if (lua_lib_path) {
        strncpy(engine->lua_lib_path, lua_lib_path, sizeof(engine->lua_lib_path) - 1);
    }

    memset(&engine->binding_ctx, 0, sizeof(engine->binding_ctx));
    pthread_mutex_init(&engine->lock, NULL);
    pthread_mutex_init(&engine->watch_lock, NULL);
    engine->watched_files = NULL;
    engine->change_cb = NULL;
    engine->change_cb_data = NULL;
    return engine;
}

static void rule_unload(loaded_rule_t *rule) {
    if (rule->L) {
        if (rule->process_func_ref != LUA_REFNIL) {
            luaL_unref(rule->L, LUA_REGISTRYINDEX, rule->process_func_ref);
        }
        lua_close(rule->L);
    }
    free(rule);
}

void rule_engine_destroy(rule_engine_t *engine) {
    if (!engine) return;

    loaded_rule_t *rule = engine->rules;
    while (rule) {
        loaded_rule_t *next = rule->next;
        rule_unload(rule);
        rule = next;
    }

    rule_file_info_t *info = engine->watched_files;
    while (info) {
        rule_file_info_t *next = info->next;
        free(info);
        info = next;
    }

    pthread_mutex_destroy(&engine->lock);
    pthread_mutex_destroy(&engine->watch_lock);
    free(engine);
}

static int rule_create_vm(rule_engine_t *engine, const char *script_path,
    lua_State **out_L, int *out_func_ref) {

    lua_State *L = luaL_newstate();
    if (!L) return EG_NOMEM;

    luaL_openlibs(L);

    lua_binding_open_gw_lib(L, &engine->binding_ctx);

    if (engine->lua_lib_path[0] != '\0') {
        char package_path[1024];
        snprintf(package_path, sizeof(package_path), "%s/?.lua", engine->lua_lib_path);
        lua_getglobal(L, "package");
        lua_pushstring(L, "path");
        lua_pushstring(L, package_path);
        lua_settable(L, -3);
        lua_pop(L, 1);
    }

    if (luaL_loadfile(L, script_path) != LUA_OK) {
        EG_LOG_ERROR("Failed to load script %s: %s",
            script_path, lua_tostring(L, -1));
        lua_close(L);
        return EG_ERROR;
    }

    if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
        EG_LOG_ERROR("Failed to execute script %s: %s",
            script_path, lua_tostring(L, -1));
        lua_close(L);
        return EG_ERROR;
    }

    lua_getglobal(L, "process");
    if (!lua_isfunction(L, -1)) {
        EG_LOG_ERROR("Script %s missing 'process' function", script_path);
        lua_pop(L, 1);
        lua_close(L);
        return EG_ERROR;
    }

    int func_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    if (func_ref == LUA_REFNIL) {
        EG_LOG_ERROR("Failed to get reference to 'process' function");
        lua_close(L);
        return EG_ERROR;
    }

    *out_L = L;
    *out_func_ref = func_ref;
    return EG_OK;
}

static int rule_compare(const void *a, const void *b) {
    const loaded_rule_t *ra = *(const loaded_rule_t **)a;
    const loaded_rule_t *rb = *(const loaded_rule_t **)b;
    return ra->info.priority - rb->info.priority;
}

static void rule_engine_sort_rules(rule_engine_t *engine) {
    if (!engine->rules || !engine->rules->next) return;

    int count = 0;
    loaded_rule_t *rule = engine->rules;
    while (rule) {
        count++;
        rule = rule->next;
    }

    loaded_rule_t **arr = malloc(count * sizeof(loaded_rule_t *));
    if (!arr) return;

    rule = engine->rules;
    for (int i = 0; i < count; i++) {
        arr[i] = rule;
        rule = rule->next;
    }

    qsort(arr, count, sizeof(loaded_rule_t *), rule_compare);

    engine->rules = arr[0];
    for (int i = 0; i < count - 1; i++) {
        arr[i]->next = arr[i + 1];
    }
    arr[count - 1]->next = NULL;

    free(arr);
}

int rule_engine_load_rule(rule_engine_t *engine, const char *rule_id,
    const char *script_path, const char *description, int priority) {

    if (!engine || !rule_id || !script_path) return EG_INVALID;

    loaded_rule_t *existing = engine->rules;
    while (existing) {
        if (strcmp(existing->info.rule_id, rule_id) == 0) {
            EG_LOG_WARN("Rule '%s' already loaded, reloading", rule_id);
            rule_engine_unload_rule(engine, rule_id);
            break;
        }
        existing = existing->next;
    }

    lua_State *L = NULL;
    int func_ref = LUA_REFNIL;
    if (rule_create_vm(engine, script_path, &L, &func_ref) != EG_OK) {
        return EG_ERROR;
    }

    loaded_rule_t *rule = calloc(1, sizeof(loaded_rule_t));
    if (!rule) {
        if (L) {
            luaL_unref(L, LUA_REGISTRYINDEX, func_ref);
            lua_close(L);
        }
        return EG_NOMEM;
    }

    strncpy(rule->info.rule_id, rule_id, sizeof(rule->info.rule_id) - 1);
    strncpy(rule->info.script_path, script_path, sizeof(rule->info.script_path) - 1);
    if (description) {
        strncpy(rule->info.description, description, sizeof(rule->info.description) - 1);
    }
    rule->info.priority = priority;
    rule->info.enabled = true;
    rule->L = L;
    rule->process_func_ref = func_ref;
    rule->has_last_data = false;

    rule->next = engine->rules;
    engine->rules = rule;
    engine->rule_count++;

    rule_engine_sort_rules(engine);

    EG_LOG_INFO("Rule '%s' loaded from %s (priority %d)",
        rule_id, script_path, priority);
    return EG_OK;
}

int rule_engine_load_rules_from_dir(rule_engine_t *engine, const char *rules_dir) {
    if (!engine || !rules_dir) return EG_INVALID;

    DIR *dir = opendir(rules_dir);
    if (!dir) {
        EG_LOG_ERROR("Failed to open rules directory: %s", rules_dir);
        return EG_ERROR;
    }

    int loaded = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        size_t name_len = strlen(entry->d_name);
        if (name_len < 5 || strcmp(entry->d_name + name_len - 4, ".lua") != 0) {
            continue;
        }

        char full_path[1024];
        snprintf(full_path, sizeof(full_path), "%s/%s", rules_dir, entry->d_name);

        struct stat st;
        if (stat(full_path, &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }

        char rule_id[64];
        strncpy(rule_id, entry->d_name, name_len - 4);
        rule_id[name_len - 4] = '\0';

        char desc_path[1024];
        snprintf(desc_path, sizeof(desc_path), "%s/%s.desc", rules_dir, rule_id);

        char description[256] = "";
        FILE *df = fopen(desc_path, "r");
        if (df) {
            fgets(description, sizeof(description), df);
            size_t len = strlen(description);
            while (len > 0 && (description[len-1] == '\n' || description[len-1] == '\r')) {
                description[--len] = '\0';
            }
            fclose(df);
        }

        int priority = 100;
        char prio_path[1024];
        snprintf(prio_path, sizeof(prio_path), "%s/%s.prio", rules_dir, rule_id);
        FILE *pf = fopen(prio_path, "r");
        if (pf) {
            if (fscanf(pf, "%d", &priority) != 1) priority = 100;
            fclose(pf);
        }

        if (rule_engine_load_rule(engine, rule_id, full_path, description, priority) == EG_OK) {
            loaded++;
        }
    }

    closedir(dir);
    EG_LOG_INFO("Loaded %d rules from %s", loaded, rules_dir);
    return loaded;
}

int rule_engine_unload_rule(rule_engine_t *engine, const char *rule_id) {
    if (!engine || !rule_id) return EG_INVALID;

    loaded_rule_t *rule = engine->rules, *prev = NULL;
    while (rule) {
        if (strcmp(rule->info.rule_id, rule_id) == 0) {
            if (prev) prev->next = rule->next;
            else engine->rules = rule->next;
            rule_unload(rule);
            engine->rule_count--;
            EG_LOG_INFO("Rule '%s' unloaded", rule_id);
            return EG_OK;
        }
        prev = rule;
        rule = rule->next;
    }
    return EG_ERROR;
}

static bool device_data_changed(eg_device_data_t *a, eg_device_data_t *b) {
    if (!a || !b) return true;
    if (a->tag_count != b->tag_count) return true;
    if (strcmp(a->device_id, b->device_id) != 0) return true;

    for (int i = 0; i < a->tag_count; i++) {
        if (strcmp(a->tags[i].name, b->tags[i].name) != 0) return true;
        if (strcmp(a->tags[i].value, b->tags[i].value) != 0) return true;
    }
    return false;
}

rule_result_t rule_engine_process(rule_engine_t *engine,
    eg_device_data_t *data, rule_action_cb_t action_cb, void *user_data) {

    if (!engine || !data) return RULE_RESULT_ERROR;

    engine->binding_ctx.current_data = data;
    engine->binding_ctx.action_cb = action_cb;
    engine->binding_ctx.user_data = user_data;
    engine->binding_ctx.result = RULE_RESULT_OK;
    engine->binding_ctx.action[0] = '\0';
    engine->binding_ctx.params[0] = '\0';

    loaded_rule_t *rule = engine->rules;
    while (rule) {
        if (!rule->info.enabled || !rule->L || rule->process_func_ref == LUA_REFNIL) {
            rule = rule->next;
            continue;
        }

        if (rule->has_last_data && !device_data_changed(data, &rule->last_data)) {
            rule = rule->next;
            continue;
        }

        lua_rawgeti(rule->L, LUA_REGISTRYINDEX, rule->process_func_ref);
        if (!lua_isfunction(rule->L, -1)) {
            lua_pop(rule->L, 1);
            rule = rule->next;
            continue;
        }

        if (lua_pcall(rule->L, 0, 1, 0) != LUA_OK) {
            EG_LOG_ERROR("Rule '%s' execution error: %s",
                rule->info.rule_id, lua_tostring(rule->L, -1));
            lua_pop(rule->L, 1);
            rule = rule->next;
            continue;
        }

        if (lua_isboolean(rule->L, -1)) {
            if (!lua_toboolean(rule->L, -1)) {
                lua_pop(rule->L, 1);
                memcpy(&rule->last_data, data, sizeof(eg_device_data_t));
                rule->has_last_data = true;
                rule = rule->next;
                continue;
            }
        }
        lua_pop(rule->L, 1);

        if (engine->binding_ctx.result == RULE_RESULT_SKIP) {
            engine->binding_ctx.result = RULE_RESULT_OK;
            memcpy(&rule->last_data, data, sizeof(eg_device_data_t));
            rule->has_last_data = true;
            rule = rule->next;
            continue;
        }

        EG_LOG_DEBUG("Rule '%s' matched for device '%s'",
            rule->info.rule_id, data->device_id);

        memcpy(&rule->last_data, data, sizeof(eg_device_data_t));
        rule->has_last_data = true;
        rule = rule->next;
    }

    return RULE_RESULT_OK;
}

int rule_engine_get_rule_count(rule_engine_t *engine) {
    return engine ? engine->rule_count : 0;
}

int rule_engine_get_rules(rule_engine_t *engine, rule_info_t *rules, int max_rules) {
    if (!engine || !rules) return 0;

    int count = 0;
    loaded_rule_t *rule = engine->rules;
    while (rule && count < max_rules) {
        rules[count++] = rule->info;
        rule = rule->next;
    }
    return count;
}

int rule_engine_test_script(rule_engine_t *engine, const char *script_path,
    eg_device_data_t *test_data, char *error_buf, size_t error_buf_size) {

    if (!engine || !script_path) return EG_INVALID;

    lua_State *L = NULL;
    int func_ref = LUA_REFNIL;
    if (rule_create_vm(engine, script_path, &L, &func_ref) != EG_OK) {
        if (error_buf) {
            snprintf(error_buf, error_buf_size, "Failed to load or compile script");
        }
        return EG_ERROR;
    }

    engine->binding_ctx.current_data = test_data;
    engine->binding_ctx.action_cb = NULL;
    engine->binding_ctx.user_data = NULL;
    engine->binding_ctx.result = RULE_RESULT_OK;
    engine->binding_ctx.action[0] = '\0';
    engine->binding_ctx.params[0] = '\0';

    lua_rawgeti(L, LUA_REGISTRYINDEX, func_ref);
    if (!lua_isfunction(L, -1)) {
        if (error_buf) {
            snprintf(error_buf, error_buf_size, "Missing 'process' function");
        }
        luaL_unref(L, LUA_REGISTRYINDEX, func_ref);
        lua_close(L);
        return EG_ERROR;
    }

    int ret = lua_pcall(L, 0, 1, 0);
    if (ret != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        if (error_buf && err) {
            strncpy(error_buf, err, error_buf_size - 1);
        }
        lua_pop(L, 1);
        luaL_unref(L, LUA_REGISTRYINDEX, func_ref);
        lua_close(L);
        return EG_ERROR;
    }

    if (error_buf && engine->binding_ctx.action[0]) {
        snprintf(error_buf, error_buf_size, "Action: %s, Params: %s",
            engine->binding_ctx.action, engine->binding_ctx.params);
    }

    bool result = true;
    if (lua_isboolean(L, -1)) {
        result = lua_toboolean(L, -1);
    }
    lua_pop(L, 1);

    luaL_unref(L, LUA_REGISTRYINDEX, func_ref);
    lua_close(L);
    return result ? EG_OK : EG_ERROR;
}

static uint64_t get_file_mtime(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return (uint64_t)st.st_mtime;
}

int rule_engine_reload_rule(rule_engine_t *engine, const char *rule_id) {
    if (!engine || !rule_id) return EG_INVALID;

    pthread_mutex_lock(&engine->lock);

    loaded_rule_t *rule = engine->rules;
    loaded_rule_t *prev = NULL;
    while (rule) {
        if (strcmp(rule->info.rule_id, rule_id) == 0) {
            break;
        }
        prev = rule;
        rule = rule->next;
    }

    if (!rule) {
        pthread_mutex_unlock(&engine->lock);
        return EG_ERROR;
    }

    char script_path[512];
    strncpy(script_path, rule->info.script_path, sizeof(script_path) - 1);
    char description[256];
    strncpy(description, rule->info.description, sizeof(description) - 1);
    int priority = rule->info.priority;

    if (prev) {
        prev->next = rule->next;
    } else {
        engine->rules = rule->next;
    }
    rule_unload(rule);

    pthread_mutex_unlock(&engine->lock);

    int ret = rule_engine_load_rule(engine, rule_id, script_path, description, priority);
    if (ret == EG_OK) {
        EG_LOG_INFO("Rule '%s' reloaded successfully", rule_id);
    } else {
        EG_LOG_ERROR("Failed to reload rule '%s'", rule_id);
    }

    return ret;
}

int rule_engine_reload_all(rule_engine_t *engine) {
    if (!engine) return EG_INVALID;

    EG_LOG_INFO("Reloading all rules...");

    pthread_mutex_lock(&engine->lock);
    while (engine->rules) {
        loaded_rule_t *rule = engine->rules;
        engine->rules = rule->next;
        rule_unload(rule);
    }
    pthread_mutex_unlock(&engine->lock);

    char watch_path[512];
    pthread_mutex_lock(&engine->watch_lock);
    strncpy(watch_path, engine->watch_path, sizeof(watch_path) - 1);
    pthread_mutex_unlock(&engine->watch_lock);

    int loaded = 0;
    if (watch_path[0]) {
        loaded = rule_engine_load_rules_from_dir(engine, watch_path);
    }

    EG_LOG_INFO("Reloaded %d rules", loaded);
    return loaded;
}

int rule_engine_check_file_changes(rule_engine_t *engine) {
    if (!engine) return 0;

    pthread_mutex_lock(&engine->watch_lock);

    if (engine->watch_path[0] == '\0') {
        pthread_mutex_unlock(&engine->watch_lock);
        return 0;
    }

    int changes = 0;

    DIR *dir = opendir(engine->watch_path);
    if (!dir) {
        pthread_mutex_unlock(&engine->watch_lock);
        return 0;
    }

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_type != DT_REG) continue;

        size_t len = strlen(entry->d_name);
        if (len < 5 || strcmp(entry->d_name + len - 4, ".lua") != 0) continue;

        char rule_id[64];
        strncpy(rule_id, entry->d_name, len - 4);
        rule_id[len - 4] = '\0';

        char full_path[512];
        snprintf(full_path, sizeof(full_path), "%s/%s",
            engine->watch_path, entry->d_name);

        uint64_t current_mtime = get_file_mtime(full_path);

        rule_file_info_t *info = engine->watched_files;
        bool found = false;
        while (info) {
            if (strcmp(info->rule_id, rule_id) == 0) {
                found = true;
                if (current_mtime > info->mtime) {
                    info->mtime = current_mtime;
                    changes++;
                    pthread_mutex_unlock(&engine->watch_lock);
                    rule_engine_reload_rule(engine, rule_id);
                    pthread_mutex_lock(&engine->watch_lock);
                }
                break;
            }
            info = info->next;
        }

        if (!found) {
            rule_file_info_t *new_info = calloc(1, sizeof(rule_file_info_t));
            if (new_info) {
                strncpy(new_info->rule_id, rule_id, sizeof(new_info->rule_id) - 1);
                strncpy(new_info->path, full_path, sizeof(new_info->path) - 1);
                new_info->mtime = current_mtime;
                new_info->next = engine->watched_files;
                engine->watched_files = new_info;
                changes++;

                if (engine->change_cb) {
                    pthread_mutex_unlock(&engine->watch_lock);
                    engine->change_cb(rule_id, true, false, engine->change_cb_data);
                    pthread_mutex_lock(&engine->watch_lock);
                }
            }
        }
    }

    closedir(dir);
    pthread_mutex_unlock(&engine->watch_lock);

    return changes;
}

void rule_engine_set_change_callback(rule_engine_t *engine,
    rule_change_cb_t cb, void *user_data) {

    if (!engine) return;
    pthread_mutex_lock(&engine->watch_lock);
    engine->change_cb = cb;
    engine->change_cb_data = user_data;
    pthread_mutex_unlock(&engine->watch_lock);
}

lua_State *rule_engine_get_lua_state(rule_engine_t *engine) {
    return engine && engine->rules ? engine->rules->L : NULL;
}
