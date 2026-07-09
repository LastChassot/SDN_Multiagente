#ifndef MAS_AGENT_H
#define MAS_AGENT_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "mas_types.h"

#ifdef __cplusplus
extern "C" {
#endif

// Inicializa o agente MAS com o node_id local
esp_err_t mas_agent_init(uint32_t node_id);

// Chamado a cada 100 ms pela task MAS
void mas_agent_process(void);

// Chamado do callback ESP-NOW — não bloqueia
void mas_agent_receive(const uint8_t *data, int len);

// Publica estado local de uma métrica para a rede
esp_err_t mas_agent_publish_state(const char *key, int32_t value, uint8_t confidence);

// Inicia proposta Paxos para uma ação coletiva
esp_err_t mas_agent_propose_action(const char *action_type, uint32_t target,
                                   int32_t param, uint32_t ttl_ms);

// Retorna o estado mais recente de um nó/métrica
bool mas_agent_get_env_state(uint32_t node_id, const char *key, mas_env_state_t *out);

// Calcula média dos estados conhecidos para uma métrica
bool mas_agent_get_collective_state(const char *key, int32_t *out_avg, uint8_t *out_count);

// Define limiar para disparo automático de proposta
void mas_agent_set_threshold(const char *key, int32_t threshold);

// Impressão de diagnóstico via ESP_LOGI
void mas_agent_print_status(void);
void mas_agent_print_log(void);

// Nº de decisões no log e a mais recente — p/ telemetria de gerência
uint8_t mas_agent_get_log_count(void);
bool mas_agent_get_last_decision(mas_decision_t *out);

// Injeta estado simulado (sem sensor real)
void mas_sim_inject_state(const char *key, int32_t value, uint8_t confidence);

// Registra comandos CLI do módulo MAS
void register_mas_commands(void);

#ifdef __cplusplus
}
#endif

#endif  // MAS_AGENT_H
