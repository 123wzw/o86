#ifndef EDGE_GATEWAY_RULE_CLI_H
#define EDGE_GATEWAY_RULE_CLI_H

#include "common.h"
#include "rule_engine.h"

int rule_cli_run(int argc, char *argv[]);

void rule_cli_print_help(void);

int rule_cli_test_script(const char *script_path,
    const char *test_data_file, const char *lua_lib_path);

int rule_cli_list_rules(const char *rules_dir);

int rule_cli_repl(const char *lua_lib_path);

int rule_cli_reload_rules(const char *pid_file);
int rule_cli_reload_rule(const char *pid_file, const char *rule_id);
int rule_cli_check_status(const char *pid_file);

#endif
