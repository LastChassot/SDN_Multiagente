#include "sdn_flow_table.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <string.h>

static const char *TAG = "FLOW_TABLE";
static flow_table_t g_flow_table;

esp_err_t sdn_flow_table_init(void)
{
    memset(&g_flow_table, 0, sizeof(flow_table_t));

    g_flow_table.mutex = xSemaphoreCreateMutex();
    if (g_flow_table.mutex == NULL) {
        ESP_LOGE(TAG, "Falha ao criar mutex");
        return ESP_FAIL;
    }

    g_flow_table.table_version = 1;
    g_flow_table.entry_count = 0;

    ESP_LOGI(TAG, "Flow Table inicializada (max entries: %d)", MAX_FLOW_ENTRIES);
    return ESP_OK;
}

uint32_t sdn_flow_table_add_entry(const flow_entry_t *entry)
{
    uint32_t flow_id = 0;

    xSemaphoreTake(g_flow_table.mutex, portMAX_DELAY);

    for (int i = 0; i < MAX_FLOW_ENTRIES; i++) {
        if (!g_flow_table.entries[i].valid) {
            memcpy(&g_flow_table.entries[i], entry, sizeof(flow_entry_t));
            g_flow_table.entries[i].valid = true;
            g_flow_table.entries[i].flow_id = (g_flow_table.table_version << 16) | i;
            g_flow_table.entries[i].timestamp = esp_timer_get_time() / 1000;
            g_flow_table.entries[i].last_used = g_flow_table.entries[i].timestamp;

            flow_id = g_flow_table.entries[i].flow_id;
            g_flow_table.entry_count++;
            g_flow_table.table_version++;

            ESP_LOGI(TAG, "Entry adicionada: flow_id=0x%08X, priority=%d",
                     flow_id, entry->priority);
            break;
        }
    }

    xSemaphoreGive(g_flow_table.mutex);
    return flow_id;
}

esp_err_t sdn_flow_table_remove_entry(uint32_t flow_id)
{
    esp_err_t ret = ESP_ERR_NOT_FOUND;

    xSemaphoreTake(g_flow_table.mutex, portMAX_DELAY);

    for (int i = 0; i < MAX_FLOW_ENTRIES; i++) {
        if (g_flow_table.entries[i].valid &&
            g_flow_table.entries[i].flow_id == flow_id) {
            g_flow_table.entries[i].valid = false;
            g_flow_table.entry_count--;
            g_flow_table.table_version++;
            ret = ESP_OK;
            ESP_LOGI(TAG, "Entry removida: flow_id=0x%08X", flow_id);
            break;
        }
    }

    xSemaphoreGive(g_flow_table.mutex);
    return ret;
}

flow_entry_t* sdn_flow_table_lookup(const flow_match_t *match, nexthop_live_fn is_live)
{
    flow_entry_t *best_match = NULL;
    int best_priority = -1;

    xSemaphoreTake(g_flow_table.mutex, portMAX_DELAY);

    uint64_t now = esp_timer_get_time() / 1000;

    for (int i = 0; i < MAX_FLOW_ENTRIES; i++) {
        if (!g_flow_table.entries[i].valid) continue;

        flow_entry_t *entry = &g_flow_table.entries[i];
        bool matches = true;

        if (entry->match.match_mask & MATCH_SRC_ADDR) {
            if (entry->match.src_addr != match->src_addr) matches = false;
        }
        if (entry->match.match_mask & MATCH_DST_ADDR) {
            if (entry->match.dst_addr != match->dst_addr) matches = false;
        }
        if (entry->match.match_mask & MATCH_PROTOCOL) {
            if (entry->match.protocol != match->protocol) matches = false;
        }

        // Failover por liveness: ignora regra FORWARD cujo próximo salto
        // não é mais vizinho ativo, caindo para a próxima prioridade.
        if (matches && is_live != NULL &&
            entry->action.type == ACTION_FORWARD &&
            !is_live(entry->action.next_hop)) {
            matches = false;
        }

        if (matches && (int)entry->priority > best_priority) {
            best_match = entry;
            best_priority = (int)entry->priority;
        }
    }

    if (best_match != NULL) {
        best_match->last_used = now;
        best_match->packet_count++;
    }

    xSemaphoreGive(g_flow_table.mutex);
    return best_match;
}

esp_err_t sdn_flow_table_apply_committed_change(const flow_entry_t *entry)
{
    xSemaphoreTake(g_flow_table.mutex, portMAX_DELAY);

    uint64_t now = esp_timer_get_time() / 1000;

    // Propostas zero-inicializadas chegam com flow_id=0 — igual aos slots
    // vazios (memset). Sem checar valid, a regra cairia no caminho de
    // "update" do slot 0 e entry_count nunca seria incrementado.
    int slot = -1;
    bool is_update = false;

    if (entry->flow_id != 0) {
        for (int i = 0; i < MAX_FLOW_ENTRIES; i++) {
            if (g_flow_table.entries[i].valid &&
                g_flow_table.entries[i].flow_id == entry->flow_id) {
                slot = i; is_update = true;
                break;
            }
        }
    }

    // Mesmo match já instalado → atualiza em vez de duplicar (propostas
    // repetidas de install_rule para o mesmo destino)
    if (slot < 0) {
        for (int i = 0; i < MAX_FLOW_ENTRIES; i++) {
            if (g_flow_table.entries[i].valid &&
                g_flow_table.entries[i].match.match_mask == entry->match.match_mask &&
                g_flow_table.entries[i].match.dst_addr   == entry->match.dst_addr &&
                g_flow_table.entries[i].action.type      == entry->action.type) {
                slot = i; is_update = true;
                break;
            }
        }
    }

    if (slot < 0) {
        for (int i = 0; i < MAX_FLOW_ENTRIES; i++) {
            if (!g_flow_table.entries[i].valid) {
                slot = i;
                break;
            }
        }
    }

    if (slot < 0) {
        xSemaphoreGive(g_flow_table.mutex);
        ESP_LOGE(TAG, "Flow table cheia — commit descartado");
        return ESP_ERR_NO_MEM;
    }

    memcpy(&g_flow_table.entries[slot], entry, sizeof(flow_entry_t));
    g_flow_table.entries[slot].valid = true;
    // Carimbo local: o proposer envia timestamp/last_used zerados, e
    // last_used=0 faria o cleanup expirar a regra no ciclo seguinte
    g_flow_table.entries[slot].timestamp = now;
    g_flow_table.entries[slot].last_used = now;
    if (g_flow_table.entries[slot].flow_id == 0) {
        g_flow_table.entries[slot].flow_id =
            (g_flow_table.table_version << 16) | slot;
    }
    if (!is_update) {
        g_flow_table.entry_count++;
    }

    // entry->version vem zerado nas propostas; versão 0 regrediria a tabela.
    // Todos os nós aplicam os mesmos commits na mesma ordem, então o
    // incremento local mantém as versões consistentes na rede.
    if (entry->version > g_flow_table.table_version) {
        g_flow_table.table_version = entry->version;
    } else {
        g_flow_table.table_version++;
    }

    uint32_t fid = g_flow_table.entries[slot].flow_id;
    uint32_t ver = g_flow_table.table_version;

    xSemaphoreGive(g_flow_table.mutex);

    ESP_LOGI(TAG, "Mudança aplicada via consenso: flow_id=0x%08X, version=%u",
             fid, ver);

    return ESP_OK;
}

uint32_t sdn_flow_table_get_version(void)
{
    return g_flow_table.table_version;
}

void sdn_flow_table_invalidate_nexthop(uint32_t node_id)
{
    int removed = 0;
    xSemaphoreTake(g_flow_table.mutex, portMAX_DELAY);

    for (int i = 0; i < MAX_FLOW_ENTRIES; i++) {
        if (!g_flow_table.entries[i].valid) continue;
        if (g_flow_table.entries[i].action.type == ACTION_FORWARD &&
            g_flow_table.entries[i].action.next_hop == node_id) {
            g_flow_table.entries[i].valid = false;
            if (g_flow_table.entry_count > 0) g_flow_table.entry_count--;
            g_flow_table.table_version++;
            removed++;
        }
    }

    xSemaphoreGive(g_flow_table.mutex);

    if (removed > 0) {
        ESP_LOGW(TAG, "%d entradas invalidadas (next_hop 0x%06X inacessível)",
                 removed, (unsigned int)node_id);
    }
}

void sdn_flow_table_cleanup_expired(void)
{
    xSemaphoreTake(g_flow_table.mutex, portMAX_DELAY);

    uint64_t now = esp_timer_get_time() / 1000;
    int removed = 0;

    for (int i = 0; i < MAX_FLOW_ENTRIES; i++) {
        if (!g_flow_table.entries[i].valid) continue;

        uint64_t idle_time = now - g_flow_table.entries[i].last_used;

        if (idle_time > g_flow_table.entries[i].idle_timeout) {
            g_flow_table.entries[i].valid = false;
            g_flow_table.entry_count--;
            removed++;
        }
    }

    xSemaphoreGive(g_flow_table.mutex);

    if (removed > 0) {
        ESP_LOGI(TAG, "Cleanup: %d entradas expiradas removidas", removed);
    }
}

void sdn_flow_table_clear(void)
{
    xSemaphoreTake(g_flow_table.mutex, portMAX_DELAY);
    for (int i = 0; i < MAX_FLOW_ENTRIES; i++) {
        g_flow_table.entries[i].valid = false;
    }
    g_flow_table.entry_count = 0;
    g_flow_table.table_version++;
    uint32_t v = g_flow_table.table_version;
    xSemaphoreGive(g_flow_table.mutex);
    ESP_LOGI(TAG, "Flow table limpa (version=%u)", v);
}

esp_err_t sdn_flow_table_get_snapshot(flow_entry_t *buffer, uint32_t *count)
{
    if (!buffer || !count || *count == 0) return ESP_ERR_INVALID_ARG;

    xSemaphoreTake(g_flow_table.mutex, portMAX_DELAY);
    uint32_t max = *count, n = 0;
    for (int i = 0; i < MAX_FLOW_ENTRIES && n < max; i++) {
        if (g_flow_table.entries[i].valid) {
            buffer[n++] = g_flow_table.entries[i];
        }
    }
    *count = n;
    xSemaphoreGive(g_flow_table.mutex);
    return ESP_OK;
}

void sdn_flow_table_print_stats(void)
{
    xSemaphoreTake(g_flow_table.mutex, portMAX_DELAY);

    ESP_LOGI(TAG, "=== Flow Table Stats ===");
    ESP_LOGI(TAG, "Entries: %u/%d", g_flow_table.entry_count, MAX_FLOW_ENTRIES);
    ESP_LOGI(TAG, "Version: %u", g_flow_table.table_version);

    static const char *ACT_NAMES[] = {"FORWARD", "DROP", "BROADCAST", "TO_CONTROL", "MODIFY"};
    for (int i = 0; i < MAX_FLOW_ENTRIES; i++) {
        if (g_flow_table.entries[i].valid) {
            flow_entry_t *e = &g_flow_table.entries[i];
            const char *act = (e->action.type <= ACTION_MODIFY) ? ACT_NAMES[e->action.type] : "?";
            ESP_LOGI(TAG, "  [%d] ID:0x%08X DST:0x%08X ACT:%s NH:0x%06X Pri:%d Pkts:%u Bytes:%llu",
                     i, e->flow_id, e->match.dst_addr, act, e->action.next_hop,
                     e->priority, e->packet_count, e->byte_count);
        }
    }

    xSemaphoreGive(g_flow_table.mutex);
}
