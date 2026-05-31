#include "rule_cli.h"
#include "gw_control.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <signal.h>

static volatile sig_atomic_t g_repl_running = 1;

static void sigint_handler(int sig) {
    (void)sig;
    g_repl_running = 0;
}

static int parse_tag_value(const char *line, eg_device_data_t *data) {
    if (!line || !data || data->tag_count >= 16) return -1;

    char name[64], value[256];
    const char *eq = strchr(line, '=');
    if (!eq) return -1;

    size_t name_len = eq - line;
    while (name_len > 0 && isspace((unsigned char)line[name_len-1])) name_len--;
    if (name_len == 0 || name_len >= sizeof(name)) return -1;

    strncpy(name, line, name_len);
    name[name_len] = '\0';

    const char *val_start = eq + 1;
    while (*val_start && isspace((unsigned char)*val_start)) val_start++;

    size_t val_len = strlen(val_start);
    while (val_len > 0 && isspace((unsigned char)val_start[val_len-1])) val_len--;
    if (val_len >= sizeof(value)) return -1;

    strncpy(value, val_start, val_len);
    value[val_len] = '\0';

    strncpy(data->tags[data->tag_count].name, name, sizeof(eg_tag_t) - 1);
    strncpy(data->tags[data->tag_count].value, value, sizeof(eg_tag_t) - 1);
    data->tag_count++;

    return 0;
}

static int load_test_data(const char *filename, eg_device_data_t *data) {
    if (!filename || !data) return -1;

    memset(data, 0, sizeof(*data));
    strncpy(data->device_id, "test-device", sizeof(data->device_id) - 1);
    data->timestamp = eg_get_timestamp_ms();

    FILE *f = fopen(filename, "r");
    if (!f) {
        EG_LOG_ERROR("Cannot open test data file: %s", filename);
        return -1;
    }

    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r')) {
            line[--len] = '\0';
        }

        if (len == 0 || line[0] == '#') continue;

        if (strncmp(line, "device_id=", 10) == 0) {
            strncpy(data->device_id, line + 10, sizeof(data->device_id) - 1);
        } else {
            parse_tag_value(line, data);
        }
    }

    fclose(f);
    EG_LOG_INFO("Loaded %d test tags from %s", data->tag_count, filename);
    return 0;
}

static void print_test_data(eg_device_data_t *data) {
    printf("Test Data:\n");
    printf("  Device ID: %s\n", data->device_id);
    printf("  Timestamp: %llu\n", (unsigned long long)data->timestamp);
    printf("  Tags:\n");
    for (int i = 0; i < data->tag_count; i++) {
        printf("    %s = %s\n", data->tags[i].name, data->tags[i].value);
    }
    printf("\n");
}

int rule_cli_test_script(const char *script_path,
    const char *test_data_file, const char *lua_lib_path) {

    eg_device_data_t test_data;

    if (test_data_file) {
        if (load_test_data(test_data_file, &test_data) < 0) {
            return 1;
        }
    } else {
        memset(&test_data, 0, sizeof(test_data));
        strncpy(test_data.device_id, "test-device", sizeof(test_data.device_id) - 1);
        test_data.timestamp = eg_get_timestamp_ms();
        strncpy(test_data.tags[0].name, "temperature", sizeof(eg_tag_t) - 1);
        strncpy(test_data.tags[0].value, "65.5", sizeof(eg_tag_t) - 1);
        strncpy(test_data.tags[1].name, "humidity", sizeof(eg_tag_t) - 1);
        strncpy(test_data.tags[1].value, "45.2", sizeof(eg_tag_t) - 1);
        strncpy(test_data.tags[2].name, "pressure", sizeof(eg_tag_t) - 1);
        strncpy(test_data.tags[2].value, "1.2", sizeof(eg_tag_t) - 1);
        test_data.tag_count = 3;
    }

    print_test_data(&test_data);

    rule_engine_t *engine = rule_engine_create(lua_lib_path);
    if (!engine) {
        EG_LOG_ERROR("Failed to create rule engine");
        return 1;
    }

    printf("Testing script: %s\n\n", script_path);

    char error_buf[1024] = {0};
    int ret = rule_engine_test_script(engine, script_path, &test_data,
        error_buf, sizeof(error_buf));

    if (ret == EG_OK) {
        printf("✓ Script executed successfully\n");
        if (error_buf[0]) {
            printf("  Result: %s\n", error_buf);
        }
    } else {
        printf("✗ Script execution failed\n");
        if (error_buf[0]) {
            printf("  Error: %s\n", error_buf);
        }
        rule_engine_destroy(engine);
        return 1;
    }

    rule_engine_destroy(engine);
    return 0;
}

int rule_cli_list_rules(const char *rules_dir) {
    if (!rules_dir) {
        EG_LOG_ERROR("Rules directory not specified");
        return 1;
    }

    rule_engine_t *engine = rule_engine_create(NULL);
    if (!engine) {
        EG_LOG_ERROR("Failed to create rule engine");
        return 1;
    }

    int loaded = rule_engine_load_rules_from_dir(engine, rules_dir);
    if (loaded < 0) {
        rule_engine_destroy(engine);
        return 1;
    }

    printf("Loaded %d rules from %s:\n\n", loaded, rules_dir);
    printf("%-20s %-8s %s\n", "Rule ID", "Priority", "Description");
    printf("%-20s %-8s %s\n", "--------------------", "--------", "-----------");

    rule_info_t rules[64];
    int count = rule_engine_get_rules(engine, rules, 64);
    for (int i = 0; i < count; i++) {
        printf("%-20s %-8d %s\n",
            rules[i].rule_id,
            rules[i].priority,
            rules[i].description);
    }

    rule_engine_destroy(engine);
    return 0;
}

int rule_cli_repl(const char *lua_lib_path) {
    printf("Edge Gateway Rule Engine REPL\n");
    printf("Type 'help' for commands, 'quit' to exit\n\n");

    rule_engine_t *engine = rule_engine_create(lua_lib_path);
    if (!engine) {
        EG_LOG_ERROR("Failed to create rule engine");
        return 1;
    }

    lua_State *L = rule_engine_get_lua_state(engine);
    if (!L) {
        L = luaL_newstate();
        luaL_openlibs(L);
    }

    signal(SIGINT, sigint_handler);

    char line[2048];
    while (g_repl_running) {
        printf("> ");
        fflush(stdout);

        if (!fgets(line, sizeof(line), stdin)) break;

        size_t len = strlen(line);
        while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r')) {
            line[--len] = '\0';
        }

        if (len == 0) continue;

        if (strcmp(line, "quit") == 0 || strcmp(line, "exit") == 0) {
            break;
        } else if (strcmp(line, "help") == 0) {
            printf("Commands:\n");
            printf("  help           - Show this help\n");
            printf("  quit/exit      - Exit REPL\n");
            printf("  load <file>    - Load a Lua script\n");
            printf("  rules          - List loaded rules\n");
            printf("  <lua code>     - Execute Lua code\n\n");
            continue;
        } else if (strncmp(line, "load ", 5) == 0) {
            const char *path = line + 5;
            while (*path && isspace((unsigned char)*path)) path++;

            char error_buf[1024] = {0};
            eg_device_data_t dummy = {0};
            strncpy(dummy.device_id, "repl-test", sizeof(dummy.device_id) - 1);
            dummy.timestamp = eg_get_timestamp_ms();

            int ret = rule_engine_test_script(engine, path, &dummy,
                error_buf, sizeof(error_buf));
            if (ret == EG_OK) {
                printf("✓ Loaded %s\n", path);
            } else {
                printf("✗ Failed: %s\n", error_buf);
            }
            continue;
        } else if (strcmp(line, "rules") == 0) {
            rule_info_t rules[64];
            int count = rule_engine_get_rules(engine, rules, 64);
            printf("Loaded %d rules:\n", count);
            for (int i = 0; i < count; i++) {
                printf("  %s (priority %d)\n", rules[i].rule_id, rules[i].priority);
            }
            continue;
        }

        if (luaL_dostring(L, line) != LUA_OK) {
            printf("Error: %s\n", lua_tostring(L, -1));
            lua_pop(L, 1);
        } else {
            int n = lua_gettop(L);
            if (n > 0) {
                printf("=> ");
                for (int i = 1; i <= n; i++) {
                    if (i > 1) printf(", ");
                    if (lua_isstring(L, i)) {
                        printf("%s", lua_tostring(L, i));
                    } else if (lua_isnumber(L, i)) {
                        printf("%g", lua_tonumber(L, i));
                    } else if (lua_isboolean(L, i)) {
                        printf("%s", lua_toboolean(L, i) ? "true" : "false");
                    } else if (lua_isnil(L, i)) {
                        printf("nil");
                    } else {
                        printf("[%s]", lua_typename(L, lua_type(L, i)));
                    }
                }
                printf("\n");
                lua_pop(L, n);
            }
        }
    }

    printf("\nGoodbye!\n");
    rule_engine_destroy(engine);
    return 0;
}

int rule_cli_reload_rules(const char *pid_file) {
    (void)pid_file;

    gw_control_request_t req;
    gw_control_response_t resp;

    memset(&req, 0, sizeof(req));
    req.cmd = GW_CMD_RELOAD_ALL;

    if (gw_control_send_command(&req, &resp) != EG_OK) {
        printf("Error: Failed to connect to gateway. Is it running?\n");
        return 1;
    }

    if (resp.status == 0) {
        printf("✓ %s\n", resp.message);
        printf("  Rules loaded: %d\n", resp.rule_count);
        return 0;
    } else {
        printf("✗ %s\n", resp.message);
        return 1;
    }
}

int rule_cli_reload_rule(const char *pid_file, const char *rule_id) {
    (void)pid_file;

    if (!rule_id || !rule_id[0]) {
        printf("Error: rule ID required\n");
        return 1;
    }

    gw_control_request_t req;
    gw_control_response_t resp;

    memset(&req, 0, sizeof(req));
    req.cmd = GW_CMD_RELOAD_RULE;
    strncpy(req.rule_id, rule_id, sizeof(req.rule_id) - 1);

    if (gw_control_send_command(&req, &resp) != EG_OK) {
        printf("Error: Failed to connect to gateway. Is it running?\n");
        return 1;
    }

    if (resp.status == 0) {
        printf("✓ %s\n", resp.message);
        return 0;
    } else {
        printf("✗ %s\n", resp.message);
        return 1;
    }
}

int rule_cli_check_status(const char *pid_file) {
    (void)pid_file;

    gw_control_request_t req;
    gw_control_response_t resp;

    memset(&req, 0, sizeof(req));
    req.cmd = GW_CMD_STATUS;

    if (gw_control_send_command(&req, &resp) != EG_OK) {
        printf("Gateway Status: NOT RUNNING\n");
        printf("  Socket: %s\n", GW_CONTROL_SOCKET);
        return 1;
    }

    printf("Gateway Status: RUNNING\n");
    printf("  Rules loaded:   %d\n", resp.rule_count);
    printf("  Pending data:   %d\n", resp.pending_data_count);
    printf("  Network:        %s\n", resp.network_online ? "ONLINE" : "OFFLINE");
    printf("  Message:        %s\n", resp.message);
    return 0;
}

void rule_cli_print_help(void) {
    printf("Edge Gateway Rule CLI v%s\n\n", EG_VERSION);
    printf("Usage: rule-cli <command> [options]\n\n");
    printf("Commands:\n");
    printf("  test <script.lua> [data.txt]   Test a rule script with test data\n");
    printf("  list <rules_dir>               List all rules in a directory\n");
    printf("  repl                           Start interactive Lua REPL\n");
    printf("  status                         Check gateway status\n");
    printf("  reload                         Reload all rules (hot reload)\n");
    printf("  reload-rule <rule_id>          Reload a specific rule\n");
    printf("  help                           Show this help\n\n");
    printf("Options:\n");
    printf("  --lib-path <path>              Path to Lua library directory\n");
    printf("  --help                         Show this help\n\n");
    printf("Examples:\n");
    printf("  rule-cli test lua/rules/temperature_alarm.lua\n");
    printf("  rule-cli test lua/rules/temp.lua test_data.txt\n");
    printf("  rule-cli list lua/rules\n");
    printf("  rule-cli repl\n");
    printf("  rule-cli status\n");
    printf("  rule-cli reload\n");
    printf("  rule-cli reload-rule temperature_alarm\n");
}

int rule_cli_run(int argc, char *argv[]) {
    const char *command = NULL;
    const char *script_path = NULL;
    const char *test_data_file = NULL;
    const char *rules_dir = NULL;
    const char *lua_lib_path = NULL;
    const char *rule_id = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            rule_cli_print_help();
            return 0;
        } else if (strcmp(argv[i], "--lib-path") == 0 && i + 1 < argc) {
            lua_lib_path = argv[++i];
        } else if (!command) {
            command = argv[i];
        } else if (strcmp(command, "test") == 0 && !script_path) {
            script_path = argv[i];
        } else if (strcmp(command, "test") == 0 && !test_data_file) {
            test_data_file = argv[i];
        } else if (strcmp(command, "list") == 0 && !rules_dir) {
            rules_dir = argv[i];
        } else if (strcmp(command, "reload-rule") == 0 && !rule_id) {
            rule_id = argv[i];
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            rule_cli_print_help();
            return 1;
        }
    }

    if (!command || strcmp(command, "help") == 0) {
        rule_cli_print_help();
        return command ? 0 : 1;
    }

    if (strcmp(command, "test") == 0) {
        if (!script_path) {
            fprintf(stderr, "Error: script path required for 'test' command\n\n");
            rule_cli_print_help();
            return 1;
        }
        return rule_cli_test_script(script_path, test_data_file, lua_lib_path);
    } else if (strcmp(command, "list") == 0) {
        return rule_cli_list_rules(rules_dir ? rules_dir : "lua/rules");
    } else if (strcmp(command, "repl") == 0) {
        return rule_cli_repl(lua_lib_path);
    } else if (strcmp(command, "status") == 0) {
        return rule_cli_check_status(NULL);
    } else if (strcmp(command, "reload") == 0) {
        return rule_cli_reload_rules(NULL);
    } else if (strcmp(command, "reload-rule") == 0) {
        if (!rule_id) {
            fprintf(stderr, "Error: rule ID required for 'reload-rule' command\n\n");
            rule_cli_print_help();
            return 1;
        }
        return rule_cli_reload_rule(NULL, rule_id);
    } else {
        fprintf(stderr, "Unknown command: %s\n\n", command);
        rule_cli_print_help();
        return 1;
    }
}
