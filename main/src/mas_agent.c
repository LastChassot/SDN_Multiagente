#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "mas_agent.h"
#include "mas_types.h"
#include "sdn_flow_table.h"
#include "mesh_network.h"

static const char *TAG = "MAS_AGENT";

// Intervalo de publicação: a cada N chamadas de process() (~100 ms cada)
#define PUBLISH_CYCLE_INTERVAL  15

// Estado interno de uma proposta Paxos em andamento
typedef struct {
    mas_action_t action;
    bool         active;
    uint64_t     started_at_us;
    uint8_t      promise_count;
    uint8_t      accepted_count;
    bool         accept_sent;
} mas_proposal_state_t;

// Estado estático do módulo

static uint32_t  s_node_id;
static bool      s_initialized = false;

// Tabela de estados ambientais: [nó][métrica]
static mas_env_state_t s_env_table[MAS_MAX_KNOWN_NODES][MAS_MAX_KEYS];
// Índice de node_id → slot na env_table
static uint32_t        s_known_nodes[MAS_MAX_KNOWN_NODES];
static uint8_t         s_known_count;

// Estados simulados locais
static mas_env_state_t s_local_states[MAS_MAX_KEYS];
static uint8_t         s_local_count;

// Thresholds para disparo automático
static char    s_threshold_keys[MAS_MAX_KEYS][16];
static int32_t s_threshold_values[MAS_MAX_KEYS];
static uint8_t s_threshold_count;

// Propostas Paxos
static mas_proposal_state_t s_proposals[MAS_MAX_PROPOSALS];
static uint32_t             s_proposal_counter;
static uint32_t             s_highest_promised_id;

// Log circular de decisões
static mas_decision_t s_decision_log[MAS_DECISION_LOG_SIZE];
static uint8_t        s_log_head;  // próxima posição de escrita
static uint8_t        s_log_count;  // entradas válidas
static uint32_t       s_decision_counter;

// Fila de recepção — não bloqueia no callback ESP-NOW
static StaticQueue_t      s_queue_buf;
static uint8_t            s_queue_storage[32 * sizeof(mas_paxos_msg_t)];
static QueueHandle_t      s_recv_queue;

// Mutex para as tabelas
static StaticSemaphore_t  s_mutex_buf;
static SemaphoreHandle_t  s_mutex;

// Contadores de diagnóstico
static uint32_t s_states_sent;
static uint32_t s_states_received;
static uint32_t s_proposals_initiated;
static uint32_t s_consensus_achieved;
static uint32_t s_quorum_failures;

// Contador de ciclos para cadência de publicação
static uint32_t s_cycle_count;

// Helpers internos

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

static uint8_t quorum_needed(void)
{
    uint8_t n = mesh_network_get_neighbor_count();
    return (uint8_t)((n * MAS_QUORUM_PCTG) / 100 + 1);
}

// Localiza ou aloca slot para node_id na tabela de estados
static int find_or_alloc_node_slot(uint32_t node_id)
{
    for (int i = 0; i < s_known_count; i++) {
        if (s_known_nodes[i] == node_id) return i;
    }
    if (s_known_count >= MAS_MAX_KNOWN_NODES) return -1;
    s_known_nodes[s_known_count] = node_id;
    return (int)s_known_count++;
}

// Armazena estado na env_table (com mutex já adquirido)
static void store_env_state(const mas_env_state_t *st)
{
    if (st->confidence < MAS_ENV_CONFIDENCE_MIN) return;

    int ns = find_or_alloc_node_slot(st->node_id);
    if (ns < 0) return;

    // Conta quantas keys esse nó já tem
    int key_count = 0;
    for (int k = 0; k < MAS_MAX_KEYS; k++) {
        if (s_env_table[ns][k].node_id != 0) key_count++;
    }
    // Busca key existente ou aloca nova
    int ks = -1;
    for (int k = 0; k < MAS_MAX_KEYS; k++) {
        if (s_env_table[ns][k].node_id == st->node_id &&
            strncmp(s_env_table[ns][k].key, st->key, 15) == 0) {
            ks = k;
            break;
        }
    }
    if (ks < 0) {
        for (int k = 0; k < MAS_MAX_KEYS; k++) {
            if (s_env_table[ns][k].node_id == 0) { ks = k; break; }
        }
    }
    if (ks < 0) return;

    s_env_table[ns][ks] = *st;
}

static uint32_t new_proposal_id(void)
{
    return (s_node_id << 16) | (s_proposal_counter++ & 0xFFFF);
}

// Paxos: envio de mensagens

static void broadcast_paxos(const mas_paxos_msg_t *msg)
{
    mesh_network_broadcast((const uint8_t *)msg, sizeof(mas_paxos_msg_t));
}

static void send_prepare(int slot)
{
    mas_paxos_msg_t msg = {0};
    msg.type        = PACKET_TYPE_MAS_ACTION_PREPARE;
    msg.proposal_id = s_proposals[slot].action.proposal_id;
    msg.proposer_id = s_node_id;
    msg.action      = s_proposals[slot].action;
    broadcast_paxos(&msg);
}

static void send_accept(int slot)
{
    mas_paxos_msg_t msg = {0};
    msg.type        = PACKET_TYPE_MAS_ACTION_ACCEPT;
    msg.proposal_id = s_proposals[slot].action.proposal_id;
    msg.proposer_id = s_node_id;
    msg.action      = s_proposals[slot].action;
    broadcast_paxos(&msg);
    s_proposals[slot].accept_sent = true;
}

static void send_commit(const mas_action_t *action)
{
    mas_paxos_msg_t msg = {0};
    msg.type        = PACKET_TYPE_MAS_ACTION_COMMIT;
    msg.proposal_id = action->proposal_id;
    msg.proposer_id = s_node_id;
    msg.action      = *action;
    broadcast_paxos(&msg);
}

// Paxos: tratamento de mensagens recebidas

static void log_decision(const mas_action_t *action, uint8_t qsz)
{
    mas_decision_t *d = &s_decision_log[s_log_head];
    d->decision_id   = ++s_decision_counter;
    d->action        = *action;
    d->decided_at_ms = now_ms();
    d->quorum_size   = qsz;
    d->executed      = true;

    s_log_head = (s_log_head + 1) % MAS_DECISION_LOG_SIZE;
    if (s_log_count < MAS_DECISION_LOG_SIZE) s_log_count++;
}

static void handle_prepare(const mas_paxos_msg_t *msg)
{
    mas_paxos_msg_t reply = {0};
    reply.proposer_id = s_node_id;
    reply.proposal_id = msg->proposal_id;
    reply.action      = msg->action;

    if (msg->proposal_id > s_highest_promised_id) {
        s_highest_promised_id = msg->proposal_id;
        reply.type = PACKET_TYPE_MAS_ACTION_PROMISE;
    } else {
        reply.type = PACKET_TYPE_MAS_ACTION_PROMISE;  // NACK implícito: promise com id menor
        // Marca NACK reutilizando proposal_id=0 para distinguir
        reply.proposal_id = 0;
    }

    uint8_t mac[6];
    if (mesh_network_get_node_mac(msg->proposer_id, mac) == ESP_OK) {
        mesh_network_broadcast((const uint8_t *)&reply, sizeof(reply));
    }
}

static void handle_promise(const mas_paxos_msg_t *msg)
{
    if (msg->proposal_id == 0) {
        // NACK — registra falha mas mantém proposta até timeout
        return;
    }

    for (int i = 0; i < MAS_MAX_PROPOSALS; i++) {
        if (!s_proposals[i].active) continue;
        if (s_proposals[i].action.proposal_id != msg->proposal_id) continue;

        s_proposals[i].promise_count++;
        if (!s_proposals[i].accept_sent &&
            s_proposals[i].promise_count >= quorum_needed()) {
            send_accept(i);
        }
        return;
    }
}

static void handle_accept(const mas_paxos_msg_t *msg)
{
    if (msg->proposal_id < s_highest_promised_id) return;

    s_highest_promised_id = msg->proposal_id;

    mas_paxos_msg_t reply = {0};
    reply.type        = PACKET_TYPE_MAS_ACTION_ACCEPTED;
    reply.proposal_id = msg->proposal_id;
    reply.proposer_id = s_node_id;
    reply.action      = msg->action;

    uint8_t mac[6];
    if (mesh_network_get_node_mac(msg->proposer_id, mac) == ESP_OK) {
        mesh_network_broadcast((const uint8_t *)&reply, sizeof(reply));
    }
}

static void handle_accepted(const mas_paxos_msg_t *msg)
{
    for (int i = 0; i < MAS_MAX_PROPOSALS; i++) {
        if (!s_proposals[i].active) continue;
        if (s_proposals[i].action.proposal_id != msg->proposal_id) continue;

        s_proposals[i].accepted_count++;
        uint8_t q = quorum_needed();
        if (s_proposals[i].accepted_count >= q) {
            send_commit(&s_proposals[i].action);
            log_decision(&s_proposals[i].action, q);
            s_consensus_achieved++;
            s_proposals[i].active = false;
        }
        return;
    }
}

static void handle_commit(const mas_paxos_msg_t *msg)
{
    // Acceptors que não eram o proposer registram a decisão no log
    bool already = false;
    uint8_t start = (s_log_head + MAS_DECISION_LOG_SIZE - s_log_count) % MAS_DECISION_LOG_SIZE;
    for (uint8_t i = 0; i < s_log_count; i++) {
        uint8_t idx = (start + i) % MAS_DECISION_LOG_SIZE;
        if (s_decision_log[idx].action.proposal_id == msg->proposal_id) {
            already = true;
            break;
        }
    }
    if (!already) {
        log_decision(&msg->action, 0);
    }
}

static void process_paxos_msg(const mas_paxos_msg_t *msg)
{
    switch (msg->type) {
        case PACKET_TYPE_MAS_ACTION_PREPARE:   handle_prepare(msg);   break;
        case PACKET_TYPE_MAS_ACTION_PROMISE:   handle_promise(msg);   break;
        case PACKET_TYPE_MAS_ACTION_ACCEPT:    handle_accept(msg);    break;
        case PACKET_TYPE_MAS_ACTION_ACCEPTED:  handle_accepted(msg);  break;
        case PACKET_TYPE_MAS_ACTION_COMMIT:    handle_commit(msg);    break;
        default: break;
    }
}

// Ciclo cognitivo: verifica thresholds e dispara propostas

static bool has_active_proposal(void)
{
    for (int i = 0; i < MAS_MAX_PROPOSALS; i++) {
        if (s_proposals[i].active) return true;
    }
    return false;
}

static int alloc_proposal_slot(void)
{
    for (int i = 0; i < MAS_MAX_PROPOSALS; i++) {
        if (!s_proposals[i].active) return i;
    }
    return -1;
}

// Núcleo da proposta, assume s_mutex já adquirido pelo chamador.
static esp_err_t propose_action_locked(const char *action_type, uint32_t target,
                                       int32_t param, uint32_t ttl_ms);

static void cognitive_cycle(void)
{
    // Disparo por BORDA: uma decisão por travessia do limiar. O latch rearma
    // quando a média cai <= limiar, evitando propostas contínuas (drift).
    static bool alerted[MAS_MAX_KEYS] = { false };

    if (has_active_proposal()) return;

    for (uint8_t t = 0; t < s_threshold_count; t++) {
        int32_t  avg    = 0;
        uint8_t  cnt    = 0;
        bool     self_above = false;

        // Agrega estados da env_table
        for (int n = 0; n < (int)s_known_count; n++) {
            for (int k = 0; k < MAS_MAX_KEYS; k++) {
                mas_env_state_t *e = &s_env_table[n][k];
                if (e->node_id == 0) continue;
                if (strncmp(e->key, s_threshold_keys[t], 15) != 0) continue;
                if (e->confidence < MAS_ENV_CONFIDENCE_MIN) continue;
                avg += e->value;
                cnt++;
                if (e->node_id == s_node_id && e->value > s_threshold_values[t]) {
                    self_above = true;
                }
            }
        }

        // Inclui estados simulados locais
        for (uint8_t l = 0; l < s_local_count; l++) {
            if (strncmp(s_local_states[l].key, s_threshold_keys[t], 15) != 0) continue;
            avg += s_local_states[l].value;
            cnt++;
            if (s_local_states[l].value > s_threshold_values[t]) self_above = true;
        }

        if (cnt == 0) continue;
        avg /= cnt;
        if (avg <= s_threshold_values[t]) { alerted[t] = false; continue; }  // rearma
        if (!self_above) continue;
        if (alerted[t]) continue;  // já decidiu nesta travessia do limiar

        // Somente o nó com menor node_id entre os detectores inicia a proposta
        bool is_leader = true;
        for (int n = 0; n < (int)s_known_count; n++) {
            if (s_known_nodes[n] == s_node_id) continue;
            for (int k = 0; k < MAS_MAX_KEYS; k++) {
                mas_env_state_t *e = &s_env_table[n][k];
                if (e->node_id == 0) continue;
                if (strncmp(e->key, s_threshold_keys[t], 15) != 0) continue;
                if (e->value > s_threshold_values[t] && e->node_id < s_node_id) {
                    is_leader = false;
                }
            }
        }
        if (!is_leader) continue;

        char action_type[16] = "threshold_alert";
        // já estamos sob s_mutex: chama o núcleo sem retravar (evita deadlock).
        propose_action_locked(action_type, 0xFFFFFFFF, avg, MAS_PROPOSAL_TIMEOUT_MS);
        alerted[t] = true;  // trava até o limiar ser cruzado de novo
        break;
    }
}

// API pública

esp_err_t mas_agent_init(uint32_t node_id)
{
    if (s_initialized) return ESP_OK;

    s_node_id = node_id;
    memset(s_env_table,    0, sizeof(s_env_table));
    memset(s_known_nodes,  0, sizeof(s_known_nodes));
    memset(s_local_states, 0, sizeof(s_local_states));
    memset(s_proposals,    0, sizeof(s_proposals));
    memset(s_decision_log, 0, sizeof(s_decision_log));
    memset(s_threshold_keys, 0, sizeof(s_threshold_keys));
    memset(s_threshold_values, 0, sizeof(s_threshold_values));

    s_known_count          = 0;
    s_local_count          = 0;
    s_threshold_count      = 0;
    s_proposal_counter     = 0;
    s_highest_promised_id  = 0;
    s_log_head             = 0;
    s_log_count            = 0;
    s_decision_counter     = 0;
    s_cycle_count          = 0;
    s_states_sent          = 0;
    s_states_received      = 0;
    s_proposals_initiated  = 0;
    s_consensus_achieved   = 0;
    s_quorum_failures      = 0;

    s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_buf);
    s_recv_queue = xQueueCreateStatic(32, sizeof(mas_paxos_msg_t),
                                      s_queue_storage, &s_queue_buf);

    s_initialized = true;
    ESP_LOGI(TAG, "MAS Agent iniciado. Node ID: 0x%06X", (unsigned int)node_id);
    return ESP_OK;
}

void mas_agent_process(void)
{
    if (!s_initialized) return;

    // Drena fila de recepção
    mas_paxos_msg_t msg;
    while (xQueueReceive(s_recv_queue, &msg, 0) == pdTRUE) {
        if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
            process_paxos_msg(&msg);
            xSemaphoreGive(s_mutex);
        }
    }

    s_cycle_count++;

    // Publica estados locais a cada PUBLISH_CYCLE_INTERVAL ciclos
    if (s_cycle_count % PUBLISH_CYCLE_INTERVAL == 0) {
        for (uint8_t i = 0; i < s_local_count; i++) {
            mas_agent_publish_state(s_local_states[i].key,
                                    s_local_states[i].value,
                                    s_local_states[i].confidence);
        }
    }

    // Ciclo cognitivo
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        cognitive_cycle();
        xSemaphoreGive(s_mutex);
    }

    // Verifica timeouts de propostas
    uint64_t now_us = (uint64_t)esp_timer_get_time();
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        for (int i = 0; i < MAS_MAX_PROPOSALS; i++) {
            if (!s_proposals[i].active) continue;
            uint64_t elapsed_ms = (now_us - s_proposals[i].started_at_us) / 1000ULL;
            if (elapsed_ms > MAS_PROPOSAL_TIMEOUT_MS) {
                ESP_LOGW(TAG, "Proposta 0x%08X expirou (promises=%d accepted=%d)",
                         (unsigned int)s_proposals[i].action.proposal_id,
                         s_proposals[i].promise_count,
                         s_proposals[i].accepted_count);
                s_quorum_failures++;
                s_proposals[i].active = false;
            }
        }
        xSemaphoreGive(s_mutex);
    }
}

void mas_agent_receive(const uint8_t *data, int len)
{
    if (!s_initialized || data == NULL || len < 1) return;

    uint8_t ptype = data[0];

    if (ptype == PACKET_TYPE_MAS_ENV_STATE) {
        if (len < (int)sizeof(mas_env_msg_t)) return;
        const mas_env_msg_t *env_msg = (const mas_env_msg_t *)data;
        if (xSemaphoreTake(s_mutex, 0) == pdTRUE) {
            store_env_state(&env_msg->state);
            s_states_received++;
            xSemaphoreGive(s_mutex);
        }
        return;
    }

    // Mensagens Paxos vão para a fila — não bloquear o callback
    if (len < (int)sizeof(mas_paxos_msg_t)) return;
    mas_paxos_msg_t msg;
    memcpy(&msg, data, sizeof(mas_paxos_msg_t));
    xQueueSend(s_recv_queue, &msg, 0);
}

esp_err_t mas_agent_publish_state(const char *key, int32_t value, uint8_t confidence)
{
    if (!s_initialized || key == NULL) return ESP_ERR_INVALID_ARG;

    mas_env_msg_t msg = {0};
    msg.type               = PACKET_TYPE_MAS_ENV_STATE;
    msg.state.node_id      = s_node_id;
    msg.state.timestamp_ms = now_ms();
    msg.state.value        = value;
    msg.state.confidence   = confidence;
    strncpy(msg.state.key, key, sizeof(msg.state.key) - 1);

    // Armazena também na tabela local — copia local evita ponteiro para membro packed
    mas_env_state_t state_copy = msg.state;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        store_env_state(&state_copy);
        xSemaphoreGive(s_mutex);
    }

    mesh_network_broadcast((const uint8_t *)&msg, sizeof(msg));
    s_states_sent++;
    return ESP_OK;
}

static esp_err_t propose_action_locked(const char *action_type, uint32_t target,
                                       int32_t param, uint32_t ttl_ms)
{
    int slot = alloc_proposal_slot();
    if (slot < 0) return ESP_ERR_NO_MEM;

    mas_proposal_state_t *p = &s_proposals[slot];
    memset(p, 0, sizeof(*p));
    p->active                = true;
    p->started_at_us         = (uint64_t)esp_timer_get_time();
    p->action.proposal_id    = new_proposal_id();
    p->action.proposer_id    = s_node_id;
    p->action.target_node_id = target;
    p->action.action_param   = param;
    p->action.ttl_ms         = ttl_ms;
    strncpy(p->action.action_type, action_type, sizeof(p->action.action_type) - 1);

    send_prepare(slot);
    s_proposals_initiated++;

    ESP_LOGI(TAG, "Proposta iniciada: id=0x%08X action=%s target=0x%08X param=%d",
             (unsigned int)p->action.proposal_id, action_type,
             (unsigned int)target, (int)param);
    return ESP_OK;
}

esp_err_t mas_agent_propose_action(const char *action_type, uint32_t target,
                                   int32_t param, uint32_t ttl_ms)
{
    if (!s_initialized || action_type == NULL) return ESP_ERR_INVALID_ARG;

    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) != pdTRUE)
        return ESP_ERR_TIMEOUT;

    esp_err_t r = propose_action_locked(action_type, target, param, ttl_ms);

    xSemaphoreGive(s_mutex);
    return r;
}

bool mas_agent_get_env_state(uint32_t node_id, const char *key, mas_env_state_t *out)
{
    if (!s_initialized || key == NULL || out == NULL) return false;

    bool found = false;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        for (int n = 0; n < (int)s_known_count; n++) {
            if (s_known_nodes[n] != node_id) continue;
            for (int k = 0; k < MAS_MAX_KEYS; k++) {
                if (s_env_table[n][k].node_id == node_id &&
                    strncmp(s_env_table[n][k].key, key, 15) == 0) {
                    *out = s_env_table[n][k];
                    found = true;
                    break;
                }
            }
            break;
        }
        xSemaphoreGive(s_mutex);
    }
    return found;
}

bool mas_agent_get_collective_state(const char *key, int32_t *out_avg, uint8_t *out_count)
{
    if (!s_initialized || key == NULL) return false;

    int64_t sum = 0;
    uint8_t cnt = 0;

    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        for (int n = 0; n < (int)s_known_count; n++) {
            for (int k = 0; k < MAS_MAX_KEYS; k++) {
                mas_env_state_t *e = &s_env_table[n][k];
                if (e->node_id == 0) continue;
                if (strncmp(e->key, key, 15) != 0) continue;
                if (e->confidence < MAS_ENV_CONFIDENCE_MIN) continue;
                sum += e->value;
                cnt++;
            }
        }
        for (uint8_t l = 0; l < s_local_count; l++) {
            if (strncmp(s_local_states[l].key, key, 15) == 0) {
                sum += s_local_states[l].value;
                cnt++;
            }
        }
        xSemaphoreGive(s_mutex);
    }

    if (cnt == 0) return false;
    if (out_avg)   *out_avg   = (int32_t)(sum / cnt);
    if (out_count) *out_count = cnt;
    return true;
}

void mas_agent_set_threshold(const char *key, int32_t threshold)
{
    if (!s_initialized || key == NULL) return;

    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        // Atualiza existente
        for (uint8_t i = 0; i < s_threshold_count; i++) {
            if (strncmp(s_threshold_keys[i], key, 15) == 0) {
                s_threshold_values[i] = threshold;
                xSemaphoreGive(s_mutex);
                ESP_LOGI(TAG, "Threshold atualizado: %s > %d", key, (int)threshold);
                return;
            }
        }
        if (s_threshold_count < MAS_MAX_KEYS) {
            strncpy(s_threshold_keys[s_threshold_count], key, 15);
            s_threshold_values[s_threshold_count] = threshold;
            s_threshold_count++;
            ESP_LOGI(TAG, "Threshold definido: %s > %d", key, (int)threshold);
        }
        xSemaphoreGive(s_mutex);
    }
}

void mas_agent_print_status(void)
{
    ESP_LOGI(TAG, "=== MAS Agent Status ===");
    ESP_LOGI(TAG, "Node ID: 0x%06X", (unsigned int)s_node_id);
    ESP_LOGI(TAG, "Nós conhecidos: %u", (unsigned int)s_known_count);
    ESP_LOGI(TAG, "States sent/recv: %u/%u",
             (unsigned int)s_states_sent, (unsigned int)s_states_received);
    ESP_LOGI(TAG, "Proposals: iniciadas=%u concluidas=%u falhas=%u",
             (unsigned int)s_proposals_initiated,
             (unsigned int)s_consensus_achieved,
             (unsigned int)s_quorum_failures);
    ESP_LOGI(TAG, "Decisoes no log: %u", (unsigned int)s_log_count);

    for (uint8_t t = 0; t < s_threshold_count; t++) {
        ESP_LOGI(TAG, "  Threshold[%u]: %s > %d", t,
                 s_threshold_keys[t], (int)s_threshold_values[t]);
    }

    for (int n = 0; n < (int)s_known_count; n++) {
        for (int k = 0; k < MAS_MAX_KEYS; k++) {
            mas_env_state_t *e = &s_env_table[n][k];
            if (e->node_id == 0) continue;
            ESP_LOGI(TAG, "  [0x%06X] %s = %d (conf=%u, ts=%u ms)",
                     (unsigned int)e->node_id, e->key, (int)e->value,
                     (unsigned int)e->confidence, (unsigned int)e->timestamp_ms);
        }
    }
    ESP_LOGI(TAG, "========================");
}

void mas_agent_print_log(void)
{
    ESP_LOGI(TAG, "=== MAS Decision Log (%u entradas) ===", (unsigned int)s_log_count);
    if (s_log_count == 0) {
        ESP_LOGI(TAG, "  (vazio)");
        return;
    }
    uint8_t start = (s_log_head + MAS_DECISION_LOG_SIZE - s_log_count) % MAS_DECISION_LOG_SIZE;
    for (uint8_t i = 0; i < s_log_count; i++) {
        uint8_t idx = (start + i) % MAS_DECISION_LOG_SIZE;
        mas_decision_t *d = &s_decision_log[idx];
        ESP_LOGI(TAG, "  [%u] dec_id=%u prop=0x%08X action=%s param=%d quorum=%u ts=%u ms",
                 (unsigned int)i,
                 (unsigned int)d->decision_id,
                 (unsigned int)d->action.proposal_id,
                 d->action.action_type,
                 (int)d->action.action_param,
                 (unsigned int)d->quorum_size,
                 (unsigned int)d->decided_at_ms);
    }
    ESP_LOGI(TAG, "======================================");
}

uint8_t mas_agent_get_log_count(void)
{
    return s_log_count;
}

bool mas_agent_get_last_decision(mas_decision_t *out)
{
    if (!out || s_log_count == 0) return false;
    uint8_t idx = (s_log_head + MAS_DECISION_LOG_SIZE - 1) % MAS_DECISION_LOG_SIZE;
    *out = s_decision_log[idx];
    return true;
}

void mas_sim_inject_state(const char *key, int32_t value, uint8_t confidence)
{
    if (!s_initialized || key == NULL) return;

    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        // Busca estado existente para essa key
        int slot = -1;
        for (uint8_t i = 0; i < s_local_count; i++) {
            if (strncmp(s_local_states[i].key, key, 15) == 0) {
                slot = (int)i;
                break;
            }
        }
        if (slot < 0 && s_local_count < MAS_MAX_KEYS) {
            slot = (int)s_local_count++;
        }
        if (slot >= 0) {
            s_local_states[slot].node_id      = s_node_id;
            s_local_states[slot].timestamp_ms = now_ms();
            s_local_states[slot].value        = value;
            s_local_states[slot].confidence   = confidence;
            strncpy(s_local_states[slot].key, key, sizeof(s_local_states[slot].key) - 1);
        }
        xSemaphoreGive(s_mutex);
    }
    ESP_LOGI(TAG, "Estado simulado: %s = %d (conf=%u)", key, (int)value, (unsigned int)confidence);
}
