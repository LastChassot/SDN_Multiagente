#ifndef SDN_FLOW_TABLE_H
#define SDN_FLOW_TABLE_H

#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MAX_FLOW_ENTRIES    64
#define FLOW_PRIORITY_MAX   255
#define FLOW_TIMEOUT_MS     300000

// Tipos de pacotes — valores únicos, sem sobreposição com 0x00
#define PACKET_TYPE_DATA        0x01
#define PACKET_TYPE_CONTROL     0x02
#define PACKET_TYPE_CONSENSUS   0x03
#define PACKET_TYPE_TOPOLOGY    0x04

// Telemetria de gerência — broadcast periódico p/ o nó coletor
#define PACKET_TYPE_TELEMETRY            0x0B
// Comando remoto de gerência — um nó cabeado configura todos pela malha
#define PACKET_TYPE_REMOTE_CMD           0x0C

// Tipos de pacotes MAS
#define PACKET_TYPE_MAS_ENV_STATE        0x05
#define PACKET_TYPE_MAS_ACTION_PREPARE   0x06
#define PACKET_TYPE_MAS_ACTION_PROMISE   0x07
#define PACKET_TYPE_MAS_ACTION_ACCEPT    0x08
#define PACKET_TYPE_MAS_ACTION_ACCEPTED  0x09
#define PACKET_TYPE_MAS_ACTION_COMMIT    0x0A

typedef struct {
    uint32_t src_addr;
    uint32_t dst_addr;
    uint16_t src_port;
    uint16_t dst_port;
    uint8_t protocol;
    uint8_t match_mask;
} flow_match_t;

#define MATCH_SRC_ADDR  (1 << 0)
#define MATCH_DST_ADDR  (1 << 1)
#define MATCH_SRC_PORT  (1 << 2)
#define MATCH_DST_PORT  (1 << 3)
#define MATCH_PROTOCOL  (1 << 4)

typedef enum {
    ACTION_FORWARD,
    ACTION_DROP,
    ACTION_BROADCAST,
    ACTION_TO_CONTROL,
    ACTION_MODIFY
} flow_action_type_t;

typedef struct {
    flow_action_type_t type;
    uint32_t next_hop;
    uint8_t out_port;
    uint32_t modify_data;
} flow_action_t;

typedef struct {
    uint32_t flow_id;
    uint32_t version;
    flow_match_t match;
    flow_action_t action;
    uint8_t priority;
    uint64_t timestamp;
    uint32_t idle_timeout;
    uint64_t last_used;
    uint32_t packet_count;
    uint64_t byte_count;
    bool valid;
} flow_entry_t;

typedef struct {
    flow_entry_t entries[MAX_FLOW_ENTRIES];
    uint32_t entry_count;
    uint32_t table_version;
    SemaphoreHandle_t mutex;
} flow_table_t;

// Predicado de liveness: retorna true se o next_hop ainda é alcançável
// (vizinho ativo). Permite ao lookup pular regras FORWARD cujo próximo
// salto caiu, fazendo failover para a próxima regra de menor prioridade
// sem destruir a regra preferida — quando o salto volta, ela é reusada.
typedef bool (*nexthop_live_fn)(uint32_t next_hop);

esp_err_t sdn_flow_table_init(void);
uint32_t sdn_flow_table_add_entry(const flow_entry_t *entry);
esp_err_t sdn_flow_table_remove_entry(uint32_t flow_id);
esp_err_t sdn_flow_table_update_entry(uint32_t flow_id, const flow_entry_t *entry);
// is_live pode ser NULL para desligar o filtro de liveness (ex.: benchmark).
flow_entry_t* sdn_flow_table_lookup(const flow_match_t *match, nexthop_live_fn is_live);
esp_err_t sdn_flow_table_apply_committed_change(const flow_entry_t *entry);
uint32_t sdn_flow_table_get_version(void);
esp_err_t sdn_flow_table_get_snapshot(flow_entry_t *buffer, uint32_t *count);
void sdn_flow_table_cleanup_expired(void);
void sdn_flow_table_invalidate_nexthop(uint32_t node_id);
void sdn_flow_table_clear(void);
void sdn_flow_table_print_stats(void);

#ifdef __cplusplus
}
#endif

#endif // SDN_FLOW_TABLE_H
