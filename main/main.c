#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_now.h"
#include "esp_wifi.h"

#include "tasks_config.h"
#include "sdn_flow_table.h"
#include "sdn_consensus.h"
#include "sdn_data_plane.h"
#include "sdn_control_plane.h"
#include "mesh_network.h"
#include "remote_cmd.h"
#include "mas_agent.h"

static const char *TAG = "SDN_MESH_MAIN";

TaskHandle_t control_plane_task_handle = NULL;
TaskHandle_t consensus_task_handle = NULL;
TaskHandle_t data_plane_task_handle = NULL;
TaskHandle_t topology_task_handle = NULL;

// Exportados para demo_functions.cpp via extern
uint8_t node_mac[6];
uint32_t node_id;

// Em demo_functions.cpp
extern void console_task(void *pvParameters);
extern void telemetry_print(void);
extern void telemetry_broadcast(void);
extern void telemetry_relay_print(const uint8_t *data, int len);

static void telemetry_task(void *pvParameters)
{
    vTaskDelay(pdMS_TO_TICKS(5000));    // aguarda sistema estabilizar
    while (1) {
        telemetry_print();              // serial local (nó cabeado direto)
        telemetry_broadcast();          // malha → nó coletor
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}

static esp_err_t system_init(void)
{
    esp_err_t ret;

    ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, node_mac));
    node_id = ((uint32_t)node_mac[3] << 16) | ((uint32_t)node_mac[4] << 8) | node_mac[5];

    ESP_LOGI(TAG, "Node ID: 0x%06X (MAC: %02X:%02X:%02X:%02X:%02X:%02X)",
             (unsigned int)node_id, node_mac[0], node_mac[1], node_mac[2],
             node_mac[3], node_mac[4], node_mac[5]);

    return ESP_OK;
}

static void control_plane_task(void *pvParameters)
{
    sdn_control_plane_init(node_id);
    while (1) {
        sdn_control_plane_process();
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

static void consensus_task(void *pvParameters)
{
    sdn_consensus_init(node_id);
    while (1) {
        sdn_consensus_process();
        sdn_consensus_check_timeouts();
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static void data_plane_task(void *pvParameters)
{
    sdn_data_plane_init(node_id);
    while (1) {
        sdn_data_plane_process();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static void mas_agent_task(void *pvParameters)
{
    mas_agent_init(node_id);
    register_mas_commands();
    while (1) {
        mas_agent_process();
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

static void topology_discovery_task(void *pvParameters)
{
    // Passa o MAC real do nó — resolve bug de reconstrução de MAC por prefixo fixo
    mesh_network_init(node_id, node_mac);
    while (1) {
        esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE);
        mesh_network_process_received();
        remote_cmd_process();                        // aplica comandos remotos recebidos
        mesh_network_send_beacon();
        mesh_network_update_neighbors();
        mesh_network_recovery_step();
        mesh_network_detect_topology_changes();
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}

static void espnow_recv_cb(const esp_now_recv_info_t *recv_info,
                           const uint8_t *data, int len)
{
    if (len < 1) return;

    // Comando remoto de gerência passa POR CIMA do gate: precisa chegar a
    // todos os nós para reconfigurar a topologia independente do filtro.
    if (data[0] == PACKET_TYPE_REMOTE_CMD) {
        remote_cmd_receive(data, len);
        return;
    }

    // Gate de topologia: descarta pacotes de origens fora da allowlist.
    // Antes só os beacons eram filtrados; consenso/dgados/MAS cruzavam a
    // rede inteira fisicamente. Com este gate a allowlist vira um enlace
    // lógico real — isola partições (CE2) e reforça a topologia (CE1).
    // is_neighbor_allowed retorna true quando o filtro está desligado.
    if (recv_info && recv_info->src_addr &&
        !mesh_network_is_neighbor_allowed(recv_info->src_addr)) {
        return;
    }

    uint8_t packet_type = data[0];

    switch (packet_type) {
        case PACKET_TYPE_DATA:
            sdn_data_plane_receive(data, len);
            break;
        case PACKET_TYPE_CONTROL:
            sdn_control_plane_receive(data, len);
            break;
        case PACKET_TYPE_CONSENSUS:
            sdn_consensus_receive(data, len);
            break;
        case PACKET_TYPE_TOPOLOGY:
            mesh_network_receive(data, len);
            break;
        case PACKET_TYPE_TELEMETRY:
            // Telemetria de gerência de outro nó → repassa à serial.
            // Já passou pelo gate, então respeita partição (CE2).
            telemetry_relay_print(data, len);
            break;
        case PACKET_TYPE_MAS_ENV_STATE:
        case PACKET_TYPE_MAS_ACTION_PREPARE:
        case PACKET_TYPE_MAS_ACTION_PROMISE:
        case PACKET_TYPE_MAS_ACTION_ACCEPT:
        case PACKET_TYPE_MAS_ACTION_ACCEPTED:
        case PACKET_TYPE_MAS_ACTION_COMMIT:
            mas_agent_receive(data, len);
            break;
        default:
            ESP_LOGW(TAG, "Tipo de pacote desconhecido: 0x%02X", packet_type);
            break;
    }
}

static esp_err_t espnow_init(void)
{
    esp_err_t ret = esp_now_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Erro ao inicializar ESP-NOW: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = esp_now_register_recv_cb(espnow_recv_cb);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Erro ao registrar recv callback: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "ESP-NOW inicializado");
    return ESP_OK;
}

void app_main(void)
{
    ESP_LOGI(TAG, "=== Firmware SDN Mesh para ESP32 ===");

    ESP_ERROR_CHECK(system_init());
    ESP_ERROR_CHECK(espnow_init());
    ESP_ERROR_CHECK(sdn_flow_table_init());
    remote_cmd_init();

    xTaskCreate(consensus_task, "Consensus", CONSENSUS_STACK_SIZE,
                NULL, CONSENSUS_PRIORITY, &consensus_task_handle);

    xTaskCreate(control_plane_task, "ControlPlane", CONTROL_PLANE_STACK_SIZE,
                NULL, CONTROL_PLANE_PRIORITY, &control_plane_task_handle);

    xTaskCreate(data_plane_task, "DataPlane", DATA_PLANE_STACK_SIZE,
                NULL, DATA_PLANE_PRIORITY, &data_plane_task_handle);

    xTaskCreate(topology_discovery_task, "Topology", TOPOLOGY_STACK_SIZE,
                NULL, TOPOLOGY_DISCOVERY_PRIORITY, &topology_task_handle);

    xTaskCreate(mas_agent_task, "MASAgent", MAS_AGENT_STACK_SIZE,
                NULL, MAS_AGENT_PRIORITY, NULL);

    // Console serial para comandos de teste
    xTaskCreate(console_task, "Console", CONSOLE_STACK_SIZE,
                NULL, CONSOLE_PRIORITY, NULL);

    // Telemetria estruturada para o dashboard Streamlit
    xTaskCreate(telemetry_task, "Telemetry", 3072,
                NULL, CONSOLE_PRIORITY, NULL);

    ESP_LOGI(TAG, "Sistema iniciado! Node ID: 0x%06X", (unsigned int)node_id);
}
