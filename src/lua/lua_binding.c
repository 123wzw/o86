#include "rule_engine.h"
#include <string.h>
#include <stdlib.h>

typedef struct {
    char action[64];
    char params[1024];
    rule_result_t result;
    rule_action_cb_t action_cb;
    void *user_data;
    eg_device_data_t *current_data;
} lua_binding_ctx_t;

static int lua_gw_log(lua_State *L) {
    const char *level = luaL_checkstring(L, 1);
    const char *msg = luaL_checkstring(L, 2);

    if (strcmp(level, "info") == 0) {
        EG_LOG_INFO("[Lua] %s", msg);
    } else if (strcmp(level, "warn") == 0) {
        EG_LOG_WARN("[Lua] %s", msg);
    } else if (strcmp(level, "error") == 0) {
        EG_LOG_ERROR("[Lua] %s", msg);
    } else {
        EG_LOG_DEBUG("[Lua] %s", msg);
    }
    return 0;
}

static int lua_gw_get_tag(lua_State *L) {
    lua_binding_ctx_t *ctx = (lua_binding_ctx_t *)lua_touserdata(L, lua_upvalueindex(1));
    if (!ctx || !ctx->current_data) {
        lua_pushnil(L);
        return 1;
    }

    const char *tag_name = luaL_checkstring(L, 1);

    for (int i = 0; i < ctx->current_data->tag_count; i++) {
        if (strcmp(ctx->current_data->tags[i].name, tag_name) == 0) {
            const char *val = ctx->current_data->tags[i].value;
            char *endptr;
            double num = strtod(val, &endptr);
            if (*endptr == '\0') {
                lua_pushnumber(L, num);
            } else {
                lua_pushstring(L, val);
            }
            return 1;
        }
    }

    lua_pushnil(L);
    return 1;
}

static int lua_gw_get_tags(lua_State *L) {
    lua_binding_ctx_t *ctx = (lua_binding_ctx_t *)lua_touserdata(L, lua_upvalueindex(1));
    if (!ctx || !ctx->current_data) {
        lua_newtable(L);
        return 1;
    }

    lua_newtable(L);
    for (int i = 0; i < ctx->current_data->tag_count; i++) {
        lua_pushstring(L, ctx->current_data->tags[i].name);
        const char *val = ctx->current_data->tags[i].value;
        char *endptr;
        double num = strtod(val, &endptr);
        if (*endptr == '\0') {
            lua_pushnumber(L, num);
        } else {
            lua_pushstring(L, val);
        }
        lua_settable(L, -3);
    }
    return 1;
}

static int lua_gw_get_device_id(lua_State *L) {
    lua_binding_ctx_t *ctx = (lua_binding_ctx_t *)lua_touserdata(L, lua_upvalueindex(1));
    if (!ctx || !ctx->current_data) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushstring(L, ctx->current_data->device_id);
    return 1;
}

static int lua_gw_get_timestamp(lua_State *L) {
    lua_binding_ctx_t *ctx = (lua_binding_ctx_t *)lua_touserdata(L, lua_upvalueindex(1));
    if (!ctx || !ctx->current_data) {
        lua_pushnumber(L, 0);
        return 1;
    }
    lua_pushnumber(L, (lua_Number)ctx->current_data->timestamp);
    return 1;
}

static int lua_gw_trigger_action(lua_State *L) {
    lua_binding_ctx_t *ctx = (lua_binding_ctx_t *)lua_touserdata(L, lua_upvalueindex(1));
    if (!ctx) {
        lua_pushboolean(L, 0);
        return 1;
    }

    const char *action = luaL_checkstring(L, 1);
    const char *params = luaL_optstring(L, 2, "");

    if (ctx->action_cb) {
        rule_result_t ret = ctx->action_cb(action, params, ctx->current_data, ctx->user_data);
        lua_pushboolean(L, ret == RULE_RESULT_OK ? 1 : 0);
    } else {
        strncpy(ctx->action, action, sizeof(ctx->action) - 1);
        strncpy(ctx->params, params, sizeof(ctx->params) - 1);
        lua_pushboolean(L, 1);
    }
    return 1;
}

static int lua_gw_skip(lua_State *L) {
    lua_binding_ctx_t *ctx = (lua_binding_ctx_t *)lua_touserdata(L, lua_upvalueindex(1));
    if (ctx) {
        ctx->result = RULE_RESULT_SKIP;
    }
    return 0;
}

static const luaL_Reg gw_lib[] = {
    {"log",           lua_gw_log},
    {"get_tag",       lua_gw_get_tag},
    {"get_tags",      lua_gw_get_tags},
    {"get_device_id", lua_gw_get_device_id},
    {"get_timestamp", lua_gw_get_timestamp},
    {"trigger_action", lua_gw_trigger_action},
    {"skip",          lua_gw_skip},
    {NULL, NULL}
};

int lua_binding_open_gw_lib(lua_State *L, lua_binding_ctx_t *ctx) {
    lua_newtable(L);

    for (const luaL_Reg *reg = gw_lib; reg->name; reg++) {
        lua_pushlightuserdata(L, ctx);
        lua_pushcclosure(L, reg->func, 1);
        lua_setfield(L, -2, reg->name);
    }

    lua_setglobal(L, "gw");
    return 0;
}
