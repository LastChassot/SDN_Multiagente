#include "sdn_data_plane.h"
#include "sdn_flow_table.h"
#include "sdn_control_plane.h"
#include "mesh_network.h"
#include "esp_log.h"
#include "esp_now.h"
#include <string.h>
#include <stddef.h>

// ESP-NOW transmite no máx. 250 bytes. data_packet_t inteiro tem 284
// (payload[256]), então enviamos só cabeçalho + payload_len usados.
#define DP_HDR_LEN  ((int)offsetof(data_packet_t, payload))

static const char *TAG = "DATA_PLANE";
static QueueHandle_t packet_queue;
static uint32_t local_node_id;
static uint32_t g_rx_count = 0;

esp_err_t sdn_data_plane_init(uint32_t node_id)
{
    local_node_id = node_id;

    packet_queue = xQueueCreate(16, sizeof(data_packet_t));
    if (packet_queue == NULL) {
        ESP_LOGE(TAG, "Falha ao criar fila de pacotes");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Data Plane inicializado");
    return ESP_OK;
}

void sdn_data_plane_receive(const uint8_t *data, int len)
{
    if (len < 1 + DP_HDR_LEN) return;

    data_packet_t packet;
    memset(&packet, 0, sizeof(packet));
    int copy = len - 1;
    if (copy > (int)sizeof(packet)) copy = sizeof(packet);
    memcpy(&packet, &data[1], copy);

    xQueueSend(packet_queue, &packet, 0);
}

// Comprimento de fio: 1 (tipo) + cabeçalho + só os bytes usados do payload.
static int wire_len(const data_packet_t *packet)
{
    uint16_t plen = packet->payload_len;
    if (plen > sizeof(packet->payload)) plen = sizeof(packet->payload);
    return 1 + DP_HDR_LEN + plen;
}

static void forward_packet(const data_packet_t *packet, const flow_action_t *action)
{
    uint8_t buffer[sizeof(data_packet_t) + 1];
    buffer[0] = PACKET_TYPE_DATA;
    int wlen = wire_len(packet);
    memcpy(&buffer[1], packet, wlen - 1);

    switch (action->type) {
        case ACTION_FORWARD: {
            uint8_t next_hop_mac[6];
            if (mesh_network_get_node_mac(action->next_hop, next_hop_mac) == ESP_OK) {
                esp_err_t r = esp_now_send(next_hop_mac, buffer, wlen);
                if (r == ESP_OK) {
                    ESP_LOGI(TAG, "FORWARD dst=0x%06X via 0x%06X",
                             (unsigned int)packet->dst_addr, (unsigned int)action->next_hop);
                } else {
                    ESP_LOGW(TAG, "FORWARD falhou (%s) dst=0x%06X via 0x%06X",
                             esp_err_to_name(r), (unsigned int)packet->dst_addr,
                             (unsigned int)action->next_hop);
                }
            } else {
                ESP_LOGW(TAG, "FORWARD descartado: salto 0x%06X inacessível (dst=0x%06X)",
                         (unsigned int)action->next_hop, (unsigned int)packet->dst_addr);
            }
            break;
        }

        case ACTION_BROADCAST:
            mesh_network_broadcast(buffer, wlen);
            ESP_LOGD(TAG, "Pacote broadcast");
            break;

        case ACTION_DROP:
            ESP_LOGD(TAG, "Pacote descartado");
            break;

        case ACTION_TO_CONTROL:
            sdn_control_plane_handle_packet(packet);
            ESP_LOGD(TAG, "Pacote enviado ao Control Plane");
            break;

        default:
            ESP_LOGW(TAG, "Ação desconhecida: %d", action->type);
            break;
    }
}

void sdn_data_plane_process(void)
{
    data_packet_t packet;

    while (xQueueReceive(packet_queue, &packet, 0) == pdTRUE) {
        if (packet.dst_addr == local_node_id) {
            g_rx_count++;
            ESP_LOGI(TAG, "ENTREGA LOCAL #%u: src=0x%06X payload='%s'",
                     (unsigned int)g_rx_count, (unsigned int)packet.src_addr,
                     (char*)packet.payload);
            continue;
        }

        flow_match_t match = {
            .src_addr = packet.src_addr,
            .dst_addr = packet.dst_addr,
            .src_port = packet.src_port,
            .dst_port = packet.dst_port,
            .protocol = packet.protocol,
            .match_mask = MATCH_SRC_ADDR | MATCH_DST_ADDR | MATCH_PROTOCOL
        };

        // Passa o predicado de liveness para habilitar failover por
        // prioridade: regras cujo próximo salto caiu são puladas.
        flow_entry_t *entry = sdn_flow_table_lookup(&match, mesh_network_is_neighbor_active);

        if (entry != NULL) {
            ESP_LOGD(TAG, "Match encontrado: flow_id=0x%08X", entry->flow_id);

            entry->byte_count += packet.payload_len;

            forward_packet(&packet, &entry->action);
        } else {

            ESP_LOGD(TAG, "Table miss - enviando ao Control Plane");
            sdn_control_plane_handle_packet(&packet);
        }
    }
}

uint32_t sdn_data_plane_get_rx_count(void)
{
    return g_rx_count;
}
