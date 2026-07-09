#include "mesh_network.h"
#include "sdn_flow_table.h"
#include "esp_log.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>

static const char *TAG = "MESH_NET";

// Estado de recuperação de isolamento
typedef enum {
    RECOVERY_IDLE     = 0,
    RECOVERY_SCANNING = 1,
} recovery_state_t;

static recovery_state_t s_recovery_state  = RECOVERY_IDLE;
static uint8_t          s_recovery_cycles = 0;
#define RECOVERY_MAX_SCAN_CYCLES  8  // 8 × 2 s = 16 s de scan

// Log circular de eventos de topologia (conexão / desconexão)
#define TOPO_EVENT_LOG_SIZE 16

typedef enum {
    TOPO_EVT_CONNECTED    = 0,
    TOPO_EVT_DISCONNECTED = 1,
} topo_evt_type_t;

typedef struct {
    topo_evt_type_t type;
    uint32_t        node_id;
    uint8_t         mac[6];
    uint64_t        timestamp_ms;
} topo_event_t;

static topo_event_t s_topo_log[TOPO_EVENT_LOG_SIZE];
static uint8_t      s_topo_log_head  = 0;
static uint8_t      s_topo_log_count = 0;

typedef struct {
    neighbor_info_t neighbors[MAX_NEIGHBORS];
    uint8_t count;
    uint32_t local_node_id;
    uint8_t local_mac[6];
    SemaphoreHandle_t mutex;
    QueueHandle_t recv_queue;
    // Allowlist para simular topologia em cadeia na bancada
    uint8_t allowed_macs[MAX_ALLOWED_NEIGHBORS][6];
    uint8_t allowed_count;
    bool filter_enabled;
} neighbor_table_t;

static neighbor_table_t g_neighbor_table;

// Beacon inclui o MAC completo do remetente para que o receptor possa
// registrar o peer corretamente, sem depender de prefixo OUI hardcoded.
typedef struct {
    uint8_t type;
    uint32_t node_id;
    uint8_t sender_mac[6];
    uint16_t hop_count;
    uint32_t table_version;
    uint8_t neighbor_count;
} __attribute__((packed)) beacon_msg_t;

// Registra evento de topologia — deve ser chamado com o mutex já adquirido
static void log_topo_event(topo_evt_type_t type, uint32_t node_id, const uint8_t *mac)
{
    topo_event_t *ev = &s_topo_log[s_topo_log_head];
    ev->type         = type;
    ev->node_id      = node_id;
    ev->timestamp_ms = (uint64_t)(esp_timer_get_time() / 1000ULL);
    memcpy(ev->mac, mac, 6);
    s_topo_log_head = (uint8_t)((s_topo_log_head + 1) % TOPO_EVENT_LOG_SIZE);
    if (s_topo_log_count < TOPO_EVENT_LOG_SIZE) s_topo_log_count++;
}

static bool is_mac_allowed(const uint8_t *mac)
{
    for (int i = 0; i < g_neighbor_table.allowed_count; i++) {
        if (memcmp(g_neighbor_table.allowed_macs[i], mac, 6) == 0) {
            return true;
        }
    }
    return false;
}

esp_err_t mesh_network_init(uint32_t node_id, const uint8_t *local_mac)
{
    memset(&g_neighbor_table, 0, sizeof(neighbor_table_t));

    g_neighbor_table.local_node_id = node_id;
    memcpy(g_neighbor_table.local_mac, local_mac, 6);
    g_neighbor_table.count = 0;
    g_neighbor_table.filter_enabled = false;
    g_neighbor_table.allowed_count = 0;

    g_neighbor_table.mutex = xSemaphoreCreateMutex();
    if (g_neighbor_table.mutex == NULL) {
        ESP_LOGE(TAG, "Falha ao criar mutex");
        return ESP_FAIL;
    }

    g_neighbor_table.recv_queue = xQueueCreate(32, sizeof(beacon_msg_t));
    if (g_neighbor_table.recv_queue == NULL) {
        ESP_LOGE(TAG, "Falha ao criar fila de recepção");
        return ESP_FAIL;
    }

    uint8_t broadcast_mac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    esp_now_peer_info_t peer_info;
    memset(&peer_info, 0, sizeof(peer_info));
    memcpy(peer_info.peer_addr, broadcast_mac, 6);
    peer_info.channel = 0;
    peer_info.encrypt = false;

    esp_err_t ret = esp_now_add_peer(&peer_info);
    if (ret != ESP_OK && ret != ESP_ERR_ESPNOW_EXIST) {
        ESP_LOGE(TAG, "Falha ao adicionar peer broadcast: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "Mesh Network inicializada (Node: 0x%06X, MAC: %02X:%02X:%02X:%02X:%02X:%02X)",
             node_id,
             local_mac[0], local_mac[1], local_mac[2],
             local_mac[3], local_mac[4], local_mac[5]);
    return ESP_OK;
}

void mesh_network_send_beacon(void)
{
    beacon_msg_t beacon;
    beacon.type = PACKET_TYPE_TOPOLOGY;
    beacon.node_id = g_neighbor_table.local_node_id;
    memcpy(beacon.sender_mac, g_neighbor_table.local_mac, 6);
    beacon.hop_count = 0;
    beacon.table_version = sdn_flow_table_get_version();
    beacon.neighbor_count = g_neighbor_table.count;

    uint8_t broadcast_mac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    esp_err_t ret = esp_now_send(broadcast_mac, (uint8_t*)&beacon, sizeof(beacon));

    if (ret == ESP_OK) {
        ESP_LOGD(TAG, "Beacon enviado (vizinhos: %d)", g_neighbor_table.count);
    } else {
        ESP_LOGW(TAG, "Falha ao enviar beacon: %s", esp_err_to_name(ret));
    }
}

// Chamado do callback ESP-NOW — só enfileira, sem bloquear
void mesh_network_receive(const uint8_t *data, int len)
{
    if (len < (int)sizeof(beacon_msg_t)) return;
    beacon_msg_t beacon;
    memcpy(&beacon, data, sizeof(beacon_msg_t));
    xQueueSend(g_neighbor_table.recv_queue, &beacon, 0);
}

// Chamado da topology task — processa fila sem risco de bloquear o Wi-Fi
void mesh_network_process_received(void)
{
    beacon_msg_t beacon;
    while (xQueueReceive(g_neighbor_table.recv_queue, &beacon, 0) == pdTRUE) {
        if (beacon.node_id == g_neighbor_table.local_node_id) continue;

        if (g_neighbor_table.filter_enabled) {
            if (!is_mac_allowed(beacon.sender_mac)) {
                ESP_LOGD(TAG, "Beacon filtrado de %02X:%02X:%02X:%02X:%02X:%02X (não na allowlist)",
                         beacon.sender_mac[0], beacon.sender_mac[1], beacon.sender_mac[2],
                         beacon.sender_mac[3], beacon.sender_mac[4], beacon.sender_mac[5]);
                continue;
            }
        }

        xSemaphoreTake(g_neighbor_table.mutex, portMAX_DELAY);

        uint64_t now = esp_timer_get_time() / 1000;
        bool found = false;

        for (int i = 0; i < MAX_NEIGHBORS; i++) {
            neighbor_info_t *neighbor = &g_neighbor_table.neighbors[i];
            if (neighbor->active && neighbor->node_id == beacon.node_id) {
                neighbor->last_seen = now;
                neighbor->hop_count = beacon.hop_count + 1;
                found = true;
                ESP_LOGD(TAG, "Vizinho atualizado: 0x%06X (hops=%d)", beacon.node_id, neighbor->hop_count);
                break;
            }
        }

        if (!found) {
            for (int i = 0; i < MAX_NEIGHBORS; i++) {
                neighbor_info_t *neighbor = &g_neighbor_table.neighbors[i];
                if (!neighbor->active) {
                    neighbor->node_id = beacon.node_id;
                    neighbor->hop_count = beacon.hop_count + 1;
                    neighbor->last_seen = now;
                    neighbor->active = true;
                    neighbor->rssi = -50;
                    memcpy(neighbor->mac, beacon.sender_mac, 6);
                    g_neighbor_table.count++;
                    log_topo_event(TOPO_EVT_CONNECTED, beacon.node_id, beacon.sender_mac);

                    ESP_LOGI(TAG, "Novo vizinho: 0x%06X MAC=%02X:%02X:%02X:%02X:%02X:%02X (total: %d)",
                             beacon.node_id,
                             beacon.sender_mac[0], beacon.sender_mac[1], beacon.sender_mac[2],
                             beacon.sender_mac[3], beacon.sender_mac[4], beacon.sender_mac[5],
                             g_neighbor_table.count);

                    esp_now_peer_info_t peer_info;
                    memset(&peer_info, 0, sizeof(peer_info));
                    memcpy(peer_info.peer_addr, beacon.sender_mac, 6);
                    peer_info.channel = 0;
                    peer_info.encrypt = false;

                    esp_err_t ret = esp_now_add_peer(&peer_info);
                    if (ret != ESP_OK && ret != ESP_ERR_ESPNOW_EXIST) {
                        ESP_LOGW(TAG, "Falha ao adicionar peer: %s", esp_err_to_name(ret));
                    }
                    break;
                }
            }
        }

        xSemaphoreGive(g_neighbor_table.mutex);
    }
}

void mesh_network_update_neighbors(void)
{
    uint32_t lost_ids[MAX_NEIGHBORS];
    int      lost_count    = 0;
    bool     became_isolated = false;
    bool     changed       = false;

    xSemaphoreTake(g_neighbor_table.mutex, portMAX_DELAY);

    uint64_t now = esp_timer_get_time() / 1000;

    for (int i = 0; i < MAX_NEIGHBORS; i++) {
        neighbor_info_t *neighbor = &g_neighbor_table.neighbors[i];
        if (!neighbor->active) continue;

        uint64_t idle_time = now - neighbor->last_seen;
        if (idle_time > NEIGHBOR_TIMEOUT_MS) {
            ESP_LOGW(TAG, "Vizinho perdido: 0x%06X (timeout %llus)",
                     neighbor->node_id, idle_time / 1000);
            log_topo_event(TOPO_EVT_DISCONNECTED, neighbor->node_id, neighbor->mac);
            lost_ids[lost_count++] = neighbor->node_id;
            esp_now_del_peer(neighbor->mac);
            neighbor->active = false;
            g_neighbor_table.count--;
            changed = true;
        }
    }

    // Detecta isolamento: 0 vizinhos com filtro ativo → inicia recuperação
    if (lost_count > 0 &&
        g_neighbor_table.count == 0 &&
        g_neighbor_table.filter_enabled &&
        s_recovery_state == RECOVERY_IDLE) {
        s_recovery_state            = RECOVERY_SCANNING;
        s_recovery_cycles           = 0;
        g_neighbor_table.filter_enabled = false;
        became_isolated             = true;
    }

    xSemaphoreGive(g_neighbor_table.mutex);

    // Não invalidamos as regras do nó perdido: o lookup com liveness já as
    // ignora enquanto o salto está morto e volta a usá-las quando ele
    // reaparece — failover reversível (CE1). Apagá-las seria permanente.
    (void)lost_ids;

    if (became_isolated) {
        ESP_LOGW(TAG, "Nó ISOLADO — filtro desativado, iniciando recuperação de rota");
    } else if (changed) {
        ESP_LOGI(TAG, "Tabela de vizinhos atualizada (total: %d)", g_neighbor_table.count);
    }
}

void mesh_network_detect_topology_changes(void)
{
    static uint8_t last_count = 0;
    if (g_neighbor_table.count != last_count) {
        ESP_LOGI(TAG, "Mudança de topologia: %d -> %d vizinhos",
                 last_count, g_neighbor_table.count);
        last_count = g_neighbor_table.count;
    }
}

uint8_t mesh_network_get_neighbor_count(void)
{
    return g_neighbor_table.count;
}

esp_err_t mesh_network_get_node_mac(uint32_t node_id, uint8_t *mac)
{
    xSemaphoreTake(g_neighbor_table.mutex, portMAX_DELAY);

    for (int i = 0; i < MAX_NEIGHBORS; i++) {
        if (g_neighbor_table.neighbors[i].active &&
            g_neighbor_table.neighbors[i].node_id == node_id) {
            memcpy(mac, g_neighbor_table.neighbors[i].mac, 6);
            xSemaphoreGive(g_neighbor_table.mutex);
            return ESP_OK;
        }
    }

    xSemaphoreGive(g_neighbor_table.mutex);
    return ESP_ERR_NOT_FOUND;
}

uint8_t mesh_network_get_neighbors(neighbor_info_t *out, uint8_t max)
{
    uint8_t n = 0;
    xSemaphoreTake(g_neighbor_table.mutex, portMAX_DELAY);
    for (int i = 0; i < MAX_NEIGHBORS && n < max; i++) {
        if (g_neighbor_table.neighbors[i].active) {
            out[n++] = g_neighbor_table.neighbors[i];
        }
    }
    xSemaphoreGive(g_neighbor_table.mutex);
    return n;
}

bool mesh_network_filter_enabled(void)
{
    return g_neighbor_table.filter_enabled;
}

bool mesh_network_is_neighbor_active(uint32_t node_id)
{
    bool active = false;
    xSemaphoreTake(g_neighbor_table.mutex, portMAX_DELAY);
    for (int i = 0; i < MAX_NEIGHBORS; i++) {
        if (g_neighbor_table.neighbors[i].active &&
            g_neighbor_table.neighbors[i].node_id == node_id) {
            active = true;
            break;
        }
    }
    xSemaphoreGive(g_neighbor_table.mutex);
    return active;
}

uint32_t mesh_network_get_next_hop(uint32_t dst_node)
{
    xSemaphoreTake(g_neighbor_table.mutex, portMAX_DELAY);

    uint32_t next_hop = 0;
    uint16_t min_hops = 0xFFFF;

    for (int i = 0; i < MAX_NEIGHBORS; i++) {
        neighbor_info_t *n = &g_neighbor_table.neighbors[i];
        if (!n->active) continue;

        if (n->node_id == dst_node) {
            next_hop = dst_node;
            break;
        }
        if (n->hop_count < min_hops) {
            min_hops = n->hop_count;
            next_hop = n->node_id;
        }
    }

    xSemaphoreGive(g_neighbor_table.mutex);
    return next_hop;
}

void mesh_network_broadcast(const uint8_t *data, int len)
{
    uint8_t broadcast_mac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    esp_now_send(broadcast_mac, data, len);
}

// Allowlist API

esp_err_t mesh_network_add_allowed_neighbor(const uint8_t *mac)
{
    if (g_neighbor_table.allowed_count >= MAX_ALLOWED_NEIGHBORS) {
        ESP_LOGW(TAG, "Allowlist cheia (max %d)", MAX_ALLOWED_NEIGHBORS);
        return ESP_ERR_NO_MEM;
    }
    for (int i = 0; i < g_neighbor_table.allowed_count; i++) {
        if (memcmp(g_neighbor_table.allowed_macs[i], mac, 6) == 0) {
            return ESP_OK;  // já existe
        }
    }
    memcpy(g_neighbor_table.allowed_macs[g_neighbor_table.allowed_count], mac, 6);
    g_neighbor_table.allowed_count++;
    ESP_LOGI(TAG, "Vizinho permitido adicionado: %02X:%02X:%02X:%02X:%02X:%02X (total: %d)",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
             g_neighbor_table.allowed_count);
    return ESP_OK;
}

void mesh_network_clear_allowed_neighbors(void)
{
    g_neighbor_table.allowed_count = 0;
    memset(g_neighbor_table.allowed_macs, 0, sizeof(g_neighbor_table.allowed_macs));
    ESP_LOGI(TAG, "Allowlist limpa");
}

void mesh_network_enable_filter(bool enable)
{
    g_neighbor_table.filter_enabled = enable;
    ESP_LOGI(TAG, "Filtro de vizinhos %s", enable ? "ATIVADO" : "DESATIVADO");
}

bool mesh_network_is_neighbor_allowed(const uint8_t *mac)
{
    if (!g_neighbor_table.filter_enabled) return true;
    return is_mac_allowed(mac);
}

void mesh_network_recovery_step(void)
{
    if (s_recovery_state != RECOVERY_SCANNING) return;

    xSemaphoreTake(g_neighbor_table.mutex, portMAX_DELAY);

    if (g_neighbor_table.count > 0) {
        // Novo vizinho encontrado — adiciona à allowlist e reativa filtro
        for (int i = 0; i < MAX_NEIGHBORS; i++) {
            neighbor_info_t *n = &g_neighbor_table.neighbors[i];
            if (!n->active) continue;

            bool already = false;
            for (int j = 0; j < g_neighbor_table.allowed_count; j++) {
                if (memcmp(g_neighbor_table.allowed_macs[j], n->mac, 6) == 0) {
                    already = true;
                    break;
                }
            }
            if (!already && g_neighbor_table.allowed_count < MAX_ALLOWED_NEIGHBORS) {
                memcpy(g_neighbor_table.allowed_macs[g_neighbor_table.allowed_count],
                       n->mac, 6);
                g_neighbor_table.allowed_count++;
                ESP_LOGI(TAG, "Recuperação: bypass adicionado → 0x%06X  %02X:%02X:%02X:%02X:%02X:%02X",
                         (unsigned int)n->node_id,
                         n->mac[0], n->mac[1], n->mac[2],
                         n->mac[3], n->mac[4], n->mac[5]);
            }
        }
        g_neighbor_table.filter_enabled = true;
        s_recovery_state  = RECOVERY_IDLE;
        s_recovery_cycles = 0;
        ESP_LOGI(TAG, "Recuperação concluída — conectividade restaurada");
    } else {
        s_recovery_cycles++;
        if (s_recovery_cycles >= RECOVERY_MAX_SCAN_CYCLES) {
            // Esgotou ciclos — permanece sem filtro (modo degradado)
            s_recovery_state = RECOVERY_IDLE;
            ESP_LOGW(TAG, "Recuperação: nenhum vizinho em %d ciclos — modo degradado (filtro OFF)",
                     (int)s_recovery_cycles);
        } else {
            ESP_LOGI(TAG, "Recuperação: aguardando vizinhos... ciclo %d/%d",
                     (int)s_recovery_cycles, (int)RECOVERY_MAX_SCAN_CYCLES);
        }
    }

    xSemaphoreGive(g_neighbor_table.mutex);
}

void mesh_network_telemetry(void)
{
    xSemaphoreTake(g_neighbor_table.mutex, portMAX_DELAY);

    uint64_t now_ms = (uint64_t)(esp_timer_get_time() / 1000ULL);

    // Linha de resumo do nó — inicia um ciclo de telemetria
    printf("[TELEM] 0x%06X nbr=%d fv=%u filter=%d\n",
           (unsigned int)g_neighbor_table.local_node_id,
           (int)g_neighbor_table.count,
           (unsigned int)sdn_flow_table_get_version(),
           (int)g_neighbor_table.filter_enabled);

    // Uma linha por vizinho ativo
    for (int i = 0; i < MAX_NEIGHBORS; i++) {
        neighbor_info_t *n = &g_neighbor_table.neighbors[i];
        if (!n->active) continue;
        uint32_t age_s = (uint32_t)((now_ms - n->last_seen) / 1000ULL);
        printf("[NBR] 0x%06X %02X:%02X:%02X:%02X:%02X:%02X hops=%d age=%u\n",
               (unsigned int)n->node_id,
               n->mac[0], n->mac[1], n->mac[2],
               n->mac[3], n->mac[4], n->mac[5],
               (int)n->hop_count, (unsigned int)age_s);
    }

    // Últimos 5 eventos de topologia
    uint8_t nevents = s_topo_log_count < 5 ? s_topo_log_count : 5;
    for (int i = (int)nevents - 1; i >= 0; i--) {
        uint8_t idx = (uint8_t)((s_topo_log_head + TOPO_EVENT_LOG_SIZE - nevents + i)
                                % TOPO_EVENT_LOG_SIZE);
        topo_event_t *ev = &s_topo_log[idx];
        uint32_t boot_s = (uint32_t)(ev->timestamp_ms / 1000ULL);
        uint32_t ago_s  = (uint32_t)((now_ms - ev->timestamp_ms) / 1000ULL);
        printf("[EVT] %s 0x%06X %02X:%02X:%02X:%02X:%02X:%02X boot=%u ago=%u\n",
               ev->type == TOPO_EVT_CONNECTED ? "CONECTADO" : "DESCONECTADO",
               (unsigned int)ev->node_id,
               ev->mac[0], ev->mac[1], ev->mac[2],
               ev->mac[3], ev->mac[4], ev->mac[5],
               (unsigned int)boot_s, (unsigned int)ago_s);
    }

    xSemaphoreGive(g_neighbor_table.mutex);
}

void mesh_network_print_topology(void)
{
    xSemaphoreTake(g_neighbor_table.mutex, portMAX_DELAY);

    uint64_t now_ms = (uint64_t)(esp_timer_get_time() / 1000ULL);

    ESP_LOGI(TAG, "=== TABELA DE TOPOLOGIA ===");
    ESP_LOGI(TAG, "No local : 0x%06X  MAC: %02X:%02X:%02X:%02X:%02X:%02X",
             (unsigned int)g_neighbor_table.local_node_id,
             g_neighbor_table.local_mac[0], g_neighbor_table.local_mac[1],
             g_neighbor_table.local_mac[2], g_neighbor_table.local_mac[3],
             g_neighbor_table.local_mac[4], g_neighbor_table.local_mac[5]);
    ESP_LOGI(TAG, "Filtro   : %s", g_neighbor_table.filter_enabled ? "ON (cadeia ativa)" : "OFF (todos visíveis)");
    ESP_LOGI(TAG, "Vizinhos ativos: %d", (int)g_neighbor_table.count);

    for (int i = 0; i < MAX_NEIGHBORS; i++) {
        neighbor_info_t *n = &g_neighbor_table.neighbors[i];
        if (!n->active) continue;
        uint32_t age_s = (uint32_t)((now_ms - n->last_seen) / 1000ULL);
        ESP_LOGI(TAG, "  [ATIVO] 0x%06X  %02X:%02X:%02X:%02X:%02X:%02X  hops=%d  beacon há %us",
                 (unsigned int)n->node_id,
                 n->mac[0], n->mac[1], n->mac[2],
                 n->mac[3], n->mac[4], n->mac[5],
                 (int)n->hop_count, (unsigned int)age_s);
    }

    ESP_LOGI(TAG, "Log de eventos (%u):", (unsigned int)s_topo_log_count);
    if (s_topo_log_count == 0) {
        ESP_LOGI(TAG, "  (sem eventos ainda)");
    } else {
        for (int i = (int)s_topo_log_count - 1; i >= 0; i--) {
            uint8_t idx = (uint8_t)((s_topo_log_head + TOPO_EVENT_LOG_SIZE
                                     - s_topo_log_count + i) % TOPO_EVENT_LOG_SIZE);
            topo_event_t *ev = &s_topo_log[idx];
            uint32_t boot_s = (uint32_t)(ev->timestamp_ms / 1000ULL);
            uint32_t ago_s  = (uint32_t)((now_ms - ev->timestamp_ms) / 1000ULL);
            ESP_LOGI(TAG, "  [T+%4us] %-12s 0x%06X  %02X:%02X:%02X:%02X:%02X:%02X  (%us atras)",
                     (unsigned int)boot_s,
                     ev->type == TOPO_EVT_CONNECTED ? "CONECTADO" : "DESCONECTADO",
                     (unsigned int)ev->node_id,
                     ev->mac[0], ev->mac[1], ev->mac[2],
                     ev->mac[3], ev->mac[4], ev->mac[5],
                     (unsigned int)ago_s);
        }
    }
    ESP_LOGI(TAG, "===========================");

    xSemaphoreGive(g_neighbor_table.mutex);
}
