#ifndef MESH_NETWORK_H
#define MESH_NETWORK_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MAX_NEIGHBORS           16
#define MAX_ALLOWED_NEIGHBORS   8
// Beacons saem a cada 2s; 8s = 4 beacons perdidos antes de declarar o
// vizinho morto. Define a janela de detecção do failover (CE1) — antes
// eram 30s, longos demais para o estudo de caso.
#define NEIGHBOR_TIMEOUT_MS     8000

typedef struct {
    uint32_t node_id;
    uint8_t mac[6];
    int8_t rssi;
    uint16_t hop_count;
    uint64_t last_seen;
    bool active;
} neighbor_info_t;

// Inicializa a rede mesh com o node_id e MAC local deste nó
esp_err_t mesh_network_init(uint32_t node_id, const uint8_t *local_mac);

void mesh_network_send_beacon(void);
void mesh_network_update_neighbors(void);
void mesh_network_detect_topology_changes(void);
void mesh_network_receive(const uint8_t *data, int len);
void mesh_network_process_received(void);
uint8_t mesh_network_get_neighbor_count(void);
esp_err_t mesh_network_get_node_mac(uint32_t node_id, uint8_t *mac);
uint32_t mesh_network_get_next_hop(uint32_t dst_node);

// true se node_id é um vizinho ativo agora — usado pelo failover por
// liveness do data plane (assinatura compatível com nexthop_live_fn)
bool mesh_network_is_neighbor_active(uint32_t node_id);

// Snapshot dos vizinhos ativos (até max). Retorna a quantidade copiada.
// Usado para montar a telemetria de gerência do nó coletor.
uint8_t mesh_network_get_neighbors(neighbor_info_t *out, uint8_t max);

// Estado atual do filtro de topologia (allowlist).
bool mesh_network_filter_enabled(void);
void mesh_network_broadcast(const uint8_t *data, int len);

// Imprime tabela de vizinhos atual + log histórico de conexões/desconexões
void mesh_network_print_topology(void);

// Verifica isolamento e executa um passo de recuperação de rota — chamar após update_neighbors
void mesh_network_recovery_step(void);

// Imprime linhas de telemetria estruturada para o dashboard Streamlit
void mesh_network_telemetry(void);

// API de allowlist — simula topologia em cadeia na bancada
esp_err_t mesh_network_add_allowed_neighbor(const uint8_t *mac);
void mesh_network_clear_allowed_neighbors(void);
void mesh_network_enable_filter(bool enable);
bool mesh_network_is_neighbor_allowed(const uint8_t *mac);

#ifdef __cplusplus
}
#endif

#endif // MESH_NETWORK_H
