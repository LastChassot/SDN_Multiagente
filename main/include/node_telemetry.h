#ifndef NODE_TELEMETRY_H
#define NODE_TELEMETRY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Pacote de telemetria de gerência. Cada nó faz broadcast deste struct
// a cada ~2s; o nó coletor (cabeado) recebe e reimprime na serial para o
// dashboard. Tamanho fixo, sujeito ao gate de allowlist como qualquer
// pacote — por isso 2 coletores em lados opostos cobrem até a partição.

#define TELEM_MAX_NBR    4
#define TELEM_MAX_FLOWS  4

typedef struct {
    uint8_t  type;  // PACKET_TYPE_TELEMETRY
    uint32_t node_id;
    uint32_t flow_version;
    uint8_t  filter_on;
    uint8_t  neighbor_count;
    uint8_t  flow_count;
    uint8_t  mas_log_count;
    uint32_t rx_count;
    uint32_t heap_free;

    struct { uint32_t id; uint16_t hops; } nbrs[TELEM_MAX_NBR];

    struct {
        uint32_t dst;
        uint32_t next_hop;
        uint8_t  action;  // flow_action_type_t
        uint8_t  priority;
        uint32_t pkts;
    } flows[TELEM_MAX_FLOWS];

    // Última decisão MAS (se houver)
    uint8_t  has_decision;
    uint32_t mas_dec_id;
    char     mas_action[16];
    int32_t  mas_param;
    uint8_t  mas_quorum;
} __attribute__((packed)) telemetry_packet_t;

#ifdef __cplusplus
}
#endif

#endif  // NODE_TELEMETRY_H
