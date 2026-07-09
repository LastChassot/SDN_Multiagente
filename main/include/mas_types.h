#ifndef MAS_TYPES_H
#define MAS_TYPES_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Capacidade da rede de agentes
#define MAS_MAX_KNOWN_NODES       8
#define MAS_MAX_KEYS              4
#define MAS_DECISION_LOG_SIZE     16
#define MAS_MAX_PROPOSALS         4

// Limiares do protocolo
#define MAS_ENV_CONFIDENCE_MIN    50
#define MAS_QUORUM_PCTG           51
#define MAS_PROPOSAL_TIMEOUT_MS   2000

// Estado ambiental de um nó para uma métrica
typedef struct {
    uint32_t node_id;
    uint32_t timestamp_ms;
    char     key[16];
    int32_t  value;
    uint8_t  confidence;  // 0–100
} mas_env_state_t;

// Ação proposta por um agente
typedef struct {
    uint32_t proposal_id;
    uint32_t proposer_id;
    char     action_type[16];
    uint32_t target_node_id;
    int32_t  action_param;
    uint32_t ttl_ms;
} mas_action_t;

// Decisão acordada via Paxos
typedef struct {
    uint32_t    decision_id;
    mas_action_t action;
    uint32_t    decided_at_ms;
    uint8_t     quorum_size;
    bool        executed;
} mas_decision_t;

// Mensagem de estado ambiental (broadcast)
typedef struct {
    uint8_t        type;
    mas_env_state_t state;
} __attribute__((packed)) mas_env_msg_t;

// Mensagem do protocolo Paxos MAS
typedef struct {
    uint8_t      type;
    uint32_t     proposal_id;
    uint32_t     proposer_id;
    mas_action_t action;
} __attribute__((packed)) mas_paxos_msg_t;

// Verificação em tempo de compilação: mensagens cabem em 250 bytes (ESP-NOW)
_Static_assert(sizeof(mas_env_msg_t)   <= 250, "mas_env_msg_t excede 250 bytes");
_Static_assert(sizeof(mas_paxos_msg_t) <= 250, "mas_paxos_msg_t excede 250 bytes");

#ifdef __cplusplus
}
#endif

#endif  // MAS_TYPES_H
