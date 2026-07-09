#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_console.h"
#include "mas_agent.h"

static const char *TAG = "MAS_CLI";

static int cmd_mas_status(int argc, char **argv)
{
    mas_agent_print_status();
    return 0;
}

static int cmd_mas_log(int argc, char **argv)
{
    mas_agent_print_log();
    return 0;
}

static int cmd_mas_propose(int argc, char **argv)
{
    if (argc < 4) {
        ESP_LOGI(TAG, "Uso: mas_propose <action_type> <target_node_hex> <param>");
        return 1;
    }
    uint32_t target = (uint32_t)strtoul(argv[2], NULL, 16);
    int32_t  param  = (int32_t)atoi(argv[3]);
    esp_err_t ret = mas_agent_propose_action(argv[1], target, param, 2000);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Falha ao propor ação: %d", ret);
        return 1;
    }
    return 0;
}

static int cmd_mas_sim_state(int argc, char **argv)
{
    if (argc < 3) {
        ESP_LOGI(TAG, "Uso: mas_sim_state <key> <value>");
        return 1;
    }
    mas_sim_inject_state(argv[1], (int32_t)atoi(argv[2]), 90);
    return 0;
}

static int cmd_mas_set_threshold(int argc, char **argv)
{
    if (argc < 3) {
        ESP_LOGI(TAG, "Uso: mas_set_threshold <key> <value>");
        return 1;
    }
    mas_agent_set_threshold(argv[1], (int32_t)atoi(argv[2]));
    return 0;
}

void register_mas_commands(void)
{
    const esp_console_cmd_t cmds[] = {
        { "mas_status",        "Status do agente MAS",          NULL, cmd_mas_status,        NULL },
        { "mas_log",           "Log de decisões MAS",           NULL, cmd_mas_log,           NULL },
        { "mas_propose",       "Propõe ação via Paxos MAS",     NULL, cmd_mas_propose,       NULL },
        { "mas_sim_state",     "Injeta estado simulado no MAS", NULL, cmd_mas_sim_state,     NULL },
        { "mas_set_threshold", "Define limiar de ação MAS",     NULL, cmd_mas_set_threshold, NULL },
    };

    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    }

    ESP_LOGI(TAG, "Comandos MAS registrados.");
}
