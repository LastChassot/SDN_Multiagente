#include "sdn_consensus.h"
#include "mesh_network.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_now.h"
#include <string.h>

static const char *TAG = "CONSENSUS";
static consensus_module_t g_consensus;

esp_err_t sdn_consensus_init(uint32_t node_id)
{
    memset(&g_consensus, 0, sizeof(consensus_module_t));

    g_consensus.node_id = node_id;
    g_consensus.next_proposal_num = node_id << 16;  // Usa node_id como base
    g_consensus.highest_promised = 0;

    g_consensus.msg_queue = xQueueCreate(32, sizeof(consensus_msg_t));
    if (g_consensus.msg_queue == NULL) {
        ESP_LOGE(TAG, "Falha ao criar fila de mensagens");
        return ESP_FAIL;
    }

    g_consensus.mutex = xSemaphoreCreateMutex();
    if (g_consensus.mutex == NULL) {
        ESP_LOGE(TAG, "Falha ao criar mutex");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Módulo de consenso inicializado (Node: 0x%06X)", node_id);
    return ESP_OK;
}

static void send_consensus_msg(const consensus_msg_t *msg, const uint8_t *dest_mac)
{
    uint8_t buffer[sizeof(consensus_msg_t) + 1];
    buffer[0] = PACKET_TYPE_CONSENSUS;
    memcpy(&buffer[1], msg, sizeof(consensus_msg_t));

    if (dest_mac == NULL) {
        mesh_network_broadcast(buffer, sizeof(buffer));
    } else {
        esp_now_send(dest_mac, buffer, sizeof(buffer));
    }
}

uint8_t sdn_consensus_get_quorum(void)
{
    uint8_t neighbor_count = mesh_network_get_neighbor_count();
    return (neighbor_count * QUORUM_PERCENTAGE) / 100 + 1;
}

esp_err_t sdn_consensus_propose_change(const flow_entry_t *entry)
{
    xSemaphoreTake(g_consensus.mutex, portMAX_DELAY);

    proposal_state_t *prop = NULL;
    for (int i = 0; i < MAX_PENDING_PROPOSALS; i++) {
        if (!g_consensus.proposals[i].active) {
            prop = &g_consensus.proposals[i];
            break;
        }
    }

    if (prop == NULL) {
        xSemaphoreGive(g_consensus.mutex);
        ESP_LOGW(TAG, "Sem slots disponíveis para proposta");
        return ESP_ERR_NO_MEM;
    }

    prop->proposal_num = g_consensus.next_proposal_num++;
    prop->flow_id = entry->flow_id;
    memcpy(&prop->proposed_entry, entry, sizeof(flow_entry_t));
    prop->active = true;
    prop->start_time = esp_timer_get_time() / 1000;
    prop->promise_count = 0;
    prop->accepted_count = 0;
    prop->retry_count = 0;
    prop->is_proposer = true;

    ESP_LOGI(TAG, "Iniciando proposta #%u para flow_id=0x%08X",
             prop->proposal_num, prop->flow_id);

    consensus_msg_t msg = {
        .type = MSG_PREPARE,
        .proposal_num = prop->proposal_num,
        .node_id = g_consensus.node_id,
        .flow_id = prop->flow_id,
        .table_version = sdn_flow_table_get_version()
    };
    memcpy(&msg.flow_entry, entry, sizeof(flow_entry_t));

    send_consensus_msg(&msg, NULL);  // Broadcast

    xSemaphoreGive(g_consensus.mutex);
    return ESP_OK;
}

static void handle_prepare(const consensus_msg_t *msg)
{
    xSemaphoreTake(g_consensus.mutex, portMAX_DELAY);

    consensus_msg_t response;
    response.node_id = g_consensus.node_id;
    response.proposal_num = msg->proposal_num;
    response.flow_id = msg->flow_id;

    if (msg->proposal_num > g_consensus.highest_promised) {
        g_consensus.highest_promised = msg->proposal_num;

        response.type = MSG_PROMISE;

        ESP_LOGI(TAG, "Enviando PROMISE para proposta #%u", msg->proposal_num);
    } else {
        response.type = MSG_NACK;
        // Carrega o número já prometido para o proponente escalar acima dele.
        response.table_version = g_consensus.highest_promised;

        ESP_LOGW(TAG, "Rejeitando proposta #%u (já prometido para #%u)",
                 msg->proposal_num, g_consensus.highest_promised);
    }

    xSemaphoreGive(g_consensus.mutex);

    uint8_t proposer_mac[6];
    if (mesh_network_get_node_mac(msg->node_id, proposer_mac) == ESP_OK) {
        send_consensus_msg(&response, proposer_mac);
    }
}

static void handle_promise(const consensus_msg_t *msg)
{
    xSemaphoreTake(g_consensus.mutex, portMAX_DELAY);

    proposal_state_t *prop = NULL;
    for (int i = 0; i < MAX_PENDING_PROPOSALS; i++) {
        if (g_consensus.proposals[i].active &&
            g_consensus.proposals[i].proposal_num == msg->proposal_num &&
            g_consensus.proposals[i].is_proposer) {
            prop = &g_consensus.proposals[i];
            break;
        }
    }

    if (prop == NULL) {
        xSemaphoreGive(g_consensus.mutex);
        return;
    }

    prop->promise_count++;

    ESP_LOGI(TAG, "PROMISE recebido para proposta #%u (%d/%d)",
             msg->proposal_num, prop->promise_count, sdn_consensus_get_quorum());

    if (prop->promise_count >= sdn_consensus_get_quorum()) {
        ESP_LOGI(TAG, "Quorum atingido! Enviando ACCEPT para proposta #%u",
                 prop->proposal_num);

        consensus_msg_t accept_msg = {
            .type = MSG_ACCEPT,
            .proposal_num = prop->proposal_num,
            .node_id = g_consensus.node_id,
            .flow_id = prop->flow_id
        };
        memcpy(&accept_msg.flow_entry, &prop->proposed_entry, sizeof(flow_entry_t));

        send_consensus_msg(&accept_msg, NULL);

        prop->accepted_count = 0;
    }

    xSemaphoreGive(g_consensus.mutex);
}

static void handle_accept(const consensus_msg_t *msg)
{
    xSemaphoreTake(g_consensus.mutex, portMAX_DELAY);

    consensus_msg_t response;
    response.node_id = g_consensus.node_id;
    response.proposal_num = msg->proposal_num;
    response.flow_id = msg->flow_id;

    if (msg->proposal_num >= g_consensus.highest_promised) {
        response.type = MSG_ACCEPTED;

        ESP_LOGI(TAG, "Aceitando proposta #%u", msg->proposal_num);
    } else {
        response.type = MSG_NACK;
        response.table_version = g_consensus.highest_promised;

        ESP_LOGW(TAG, "Rejeitando ACCEPT #%u", msg->proposal_num);
    }

    xSemaphoreGive(g_consensus.mutex);

    uint8_t proposer_mac[6];
    if (mesh_network_get_node_mac(msg->node_id, proposer_mac) == ESP_OK) {
        send_consensus_msg(&response, proposer_mac);
    }
}

static void handle_accepted(const consensus_msg_t *msg)
{
    xSemaphoreTake(g_consensus.mutex, portMAX_DELAY);

    proposal_state_t *prop = NULL;
    for (int i = 0; i < MAX_PENDING_PROPOSALS; i++) {
        if (g_consensus.proposals[i].active &&
            g_consensus.proposals[i].proposal_num == msg->proposal_num &&
            g_consensus.proposals[i].is_proposer) {
            prop = &g_consensus.proposals[i];
            break;
        }
    }

    if (prop == NULL) {
        xSemaphoreGive(g_consensus.mutex);
        return;
    }

    prop->accepted_count++;

    ESP_LOGI(TAG, "ACCEPTED recebido para proposta #%u (%d/%d)",
             msg->proposal_num, prop->accepted_count, sdn_consensus_get_quorum());

    if (prop->accepted_count >= sdn_consensus_get_quorum()) {
        ESP_LOGI(TAG, "CONSENSO ALCANÇADO! Commitando proposta #%u",
                 prop->proposal_num);

        consensus_msg_t commit_msg = {
            .type = MSG_COMMIT,
            .proposal_num = prop->proposal_num,
            .node_id = g_consensus.node_id,
            .flow_id = prop->flow_id
        };
        memcpy(&commit_msg.flow_entry, &prop->proposed_entry, sizeof(flow_entry_t));

        send_consensus_msg(&commit_msg, NULL);  // Broadcast

        sdn_flow_table_apply_committed_change(&prop->proposed_entry);

        prop->active = false;
    }

    xSemaphoreGive(g_consensus.mutex);
}

static void handle_commit(const consensus_msg_t *msg)
{
    ESP_LOGI(TAG, "COMMIT recebido para proposta #%u - aplicando mudança",
             msg->proposal_num);

    // Cópia local evita ponteiro desalinhado em struct __packed
    flow_entry_t entry_copy;
    memcpy(&entry_copy, &msg->flow_entry, sizeof(flow_entry_t));
    sdn_flow_table_apply_committed_change(&entry_copy);
}

// NACK: o acceptor já prometeu a um número maior (em msg->table_version).
// Escala o número desta proposta acima dele e reenvia o PREPARE na hora —
// garante liveness mesmo quando um nó reiniciou e voltou com contador baixo.
static void handle_nack(const consensus_msg_t *msg)
{
    consensus_msg_t out;
    bool resend = false;

    xSemaphoreTake(g_consensus.mutex, portMAX_DELAY);

    // Salta para acima do nº já prometido. O +0x100 garante progresso mesmo
    // se o acceptor for firmware antigo (sem o campo) — número cresce e
    // eventualmente ultrapassa o highest_promised dele.
    uint32_t their_high = msg->table_version;
    uint32_t base = (their_high > g_consensus.next_proposal_num)
                    ? their_high : g_consensus.next_proposal_num;
    g_consensus.next_proposal_num = base + 0x100;

    for (int i = 0; i < MAX_PENDING_PROPOSALS; i++) {
        proposal_state_t *prop = &g_consensus.proposals[i];
        if (!prop->active || !prop->is_proposer) continue;
        if (prop->proposal_num != msg->proposal_num) continue;

        if (prop->retry_count < MAX_RETRY_ATTEMPTS) {
            prop->proposal_num  = g_consensus.next_proposal_num++;
            prop->start_time    = esp_timer_get_time() / 1000;
            prop->promise_count = 0;
            prop->accepted_count = 0;
            prop->retry_count++;

            out.type         = MSG_PREPARE;
            out.proposal_num = prop->proposal_num;
            out.node_id      = g_consensus.node_id;
            out.flow_id      = prop->flow_id;
            memcpy(&out.flow_entry, &prop->proposed_entry, sizeof(flow_entry_t));
            resend = true;
        }
        break;
    }

    xSemaphoreGive(g_consensus.mutex);

    if (resend) {
        ESP_LOGI(TAG, "NACK: reescalando proposta para #%u (acima de #%u)",
                 out.proposal_num, (unsigned int)their_high);
        send_consensus_msg(&out, NULL);
    } else {
        ESP_LOGW(TAG, "NACK recebido para proposta #%u", msg->proposal_num);
    }
}

void sdn_consensus_receive(const uint8_t *data, int len)
{
    if (len < sizeof(consensus_msg_t) + 1) return;

    consensus_msg_t msg;
    memcpy(&msg, &data[1], sizeof(consensus_msg_t));

    xQueueSend(g_consensus.msg_queue, &msg, 0);
}

void sdn_consensus_process(void)
{
    consensus_msg_t msg;

    while (xQueueReceive(g_consensus.msg_queue, &msg, 0) == pdTRUE) {
        switch (msg.type) {
            case MSG_PREPARE:
                handle_prepare(&msg);
                break;
            case MSG_PROMISE:
                handle_promise(&msg);
                break;
            case MSG_ACCEPT:
                handle_accept(&msg);
                break;
            case MSG_ACCEPTED:
                handle_accepted(&msg);
                break;
            case MSG_COMMIT:
                handle_commit(&msg);
                break;
            case MSG_NACK:
                handle_nack(&msg);
                break;
        }
    }
}

void sdn_consensus_check_timeouts(void)
{
    uint64_t now = esp_timer_get_time() / 1000;

    xSemaphoreTake(g_consensus.mutex, portMAX_DELAY);

    for (int i = 0; i < MAX_PENDING_PROPOSALS; i++) {
        proposal_state_t *prop = &g_consensus.proposals[i];

        if (!prop->active || !prop->is_proposer) continue;

        uint64_t elapsed = now - prop->start_time;

        if (elapsed > CONSENSUS_TIMEOUT_MS) {
            if (prop->retry_count < MAX_RETRY_ATTEMPTS) {
                ESP_LOGW(TAG, "Timeout proposta #%u - tentando novamente (%d/%d)",
                         prop->proposal_num, prop->retry_count + 1, MAX_RETRY_ATTEMPTS);

                prop->proposal_num = g_consensus.next_proposal_num++;
                prop->start_time = now;
                prop->promise_count = 0;
                prop->accepted_count = 0;
                prop->retry_count++;

                consensus_msg_t msg = {
                    .type = MSG_PREPARE,
                    .proposal_num = prop->proposal_num,
                    .node_id = g_consensus.node_id,
                    .flow_id = prop->flow_id
                };
                memcpy(&msg.flow_entry, &prop->proposed_entry, sizeof(flow_entry_t));
                send_consensus_msg(&msg, NULL);

            } else {
                ESP_LOGE(TAG, "Proposta #%u falhou após %d tentativas",
                         prop->proposal_num, MAX_RETRY_ATTEMPTS);
                prop->active = false;
            }
        }
    }

    xSemaphoreGive(g_consensus.mutex);
}
