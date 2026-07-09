#include "sdn_control_plane.h"
#include "sdn_consensus.h"
#include "sdn_flow_table.h"
#include "mesh_network.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <string.h>

static const char *TAG = "CONTROL_PLANE";
static uint32_t local_node_id;
static QueueHandle_t control_queue;

typedef struct {
    uint8_t type;
    uint32_t src_node;
    uint32_t dst_node;
    uint8_t payload[64];
} control_packet_t;

esp_err_t sdn_control_plane_init(uint32_t node_id)
{
    local_node_id = node_id;

    control_queue = xQueueCreate(8, sizeof(control_packet_t));
    if (control_queue == NULL) {
        ESP_LOGE(TAG, "Falha ao criar fila de controle");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Control Plane inicializado");
    return ESP_OK;
}

void sdn_control_plane_receive(const uint8_t *data, int len)
{
    if (len < sizeof(control_packet_t) + 1) return;

    control_packet_t packet;
    memcpy(&packet, &data[1], sizeof(control_packet_t));

    xQueueSend(control_queue, &packet, 0);
}

static uint32_t calculate_best_route(uint32_t dst_addr)
{
    uint32_t next_hop = mesh_network_get_next_hop(dst_addr);

    if (next_hop == 0) {
        ESP_LOGW(TAG, "Sem rota para 0x%08X - usando broadcast", (unsigned int)dst_addr);
        return 0xFFFFFFFF;
    }

    return next_hop;
}

void sdn_control_plane_handle_packet(const data_packet_t *packet)
{
    ESP_LOGI(TAG, "Processando table miss para dst=0x%08X", (unsigned int)packet->dst_addr);

    uint32_t next_hop = calculate_best_route(packet->dst_addr);

    flow_entry_t new_entry = {
        .flow_id = 0,
        .version = 0,
        .match = {
            .src_addr = packet->src_addr,
            .dst_addr = packet->dst_addr,
            .protocol = packet->protocol,
            .match_mask = MATCH_SRC_ADDR | MATCH_DST_ADDR | MATCH_PROTOCOL
        },
        .priority = 10,
        .idle_timeout = FLOW_TIMEOUT_MS,
        .packet_count = 0,
        .byte_count = 0,
        .valid = true
    };


    if (next_hop == 0xFFFFFFFF) {
        new_entry.action.type = ACTION_BROADCAST;
    } else {
        new_entry.action.type = ACTION_FORWARD;
        new_entry.action.next_hop = next_hop;
    }

    ESP_LOGI(TAG, "Propondo nova Flow Rule via consenso");

    esp_err_t ret = sdn_consensus_propose_change(&new_entry);

    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Proposta iniciada com sucesso");
    } else {
        ESP_LOGE(TAG, "Falha ao iniciar proposta");
    }
}

void sdn_control_plane_process(void)
{
    control_packet_t packet;

    while (xQueueReceive(control_queue, &packet, 0) == pdTRUE) {
        ESP_LOGD(TAG, "Processando pacote de controle tipo %d", packet.type);

        // Aqui podem ser implementadas outras funções de controle:
        // - Agregação de fluxos
        // - Otimização de rotas
        // - Balanceamento de carga
        // - QoS
    }


    static uint64_t last_cleanup = 0;
    uint64_t now = esp_timer_get_time() / 1000;

    if (now - last_cleanup > 60000) {  // A cada 60 segundos
        sdn_flow_table_cleanup_expired();
        last_cleanup = now;
    }
}
