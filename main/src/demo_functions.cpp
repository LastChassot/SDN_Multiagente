#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_console.h"
#include "esp_timer.h"
#include <cstring>

#include "sdn_flow_table.h"
#include "sdn_consensus.h"
#include "sdn_data_plane.h"
#include "sdn_control_plane.h"
#include "mesh_network.h"
#include "mas_agent.h"
#include "node_telemetry.h"
#include "remote_cmd.h"
#include "freertos/queue.h"

static const char *TAG = "DEMO";

static const char *ACT_NAMES[] = {"FORWARD", "DROP", "BROADCAST", "TO_CONTROL", "MODIFY"};

// Declarados em main.c
extern uint32_t node_id;
extern uint8_t node_mac[6];

static int cmd_stats(int argc, char **argv)
{
    ESP_LOGI(TAG, "=== ESTATÍSTICAS DO SISTEMA ===");
    sdn_flow_table_print_stats();
    ESP_LOGI(TAG, "Vizinhos ativos: %d", mesh_network_get_neighbor_count());
    ESP_LOGI(TAG, "Versão da Flow Table: %u", (unsigned int)sdn_flow_table_get_version());
    ESP_LOGI(TAG, "Pacotes entregues localmente: %u", (unsigned int)sdn_data_plane_get_rx_count());
    ESP_LOGI(TAG, "================================");
    return 0;
}

static int cmd_install_rule(int argc, char **argv)
{
    if (argc < 2) {
        ESP_LOGI(TAG, "Uso: install_rule <dst_addr_hex>");
        ESP_LOGI(TAG, "Exemplo: install_rule FFFFFFFF");
        return 1;
    }

    uint32_t dst_addr = (uint32_t)strtoul(argv[1], NULL, 16);
    ESP_LOGI(TAG, "=== INSTALANDO REGRA VIA CONSENSO ===");
    ESP_LOGI(TAG, "Destino: 0x%08X", (unsigned int)dst_addr);

    flow_entry_t rule = {};
    rule.match.dst_addr = dst_addr;
    rule.match.match_mask = MATCH_DST_ADDR;
    rule.action.type = ACTION_BROADCAST;
    rule.priority = 50;
    rule.idle_timeout = FLOW_TIMEOUT_MS;
    rule.valid = true;

    esp_err_t ret = sdn_consensus_propose_change(&rule);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Proposta iniciada! Aguarde o consenso...");
    } else {
        ESP_LOGE(TAG, "Falha ao iniciar proposta!");
    }
    return 0;
}

static int cmd_send_packet(int argc, char **argv)
{
    if (argc < 2) {
        ESP_LOGI(TAG, "Uso: send_packet <dst_addr_hex> [mensagem]");
        ESP_LOGI(TAG, "Exemplo: send_packet 000003 \"Hello World\"");
        return 1;
    }

    uint32_t dst_addr = (uint32_t)strtoul(argv[1], NULL, 16);
    const char *message = (argc >= 3) ? argv[2] : "Test Packet";

    ESP_LOGI(TAG, "=== ENVIANDO PACOTE ===");
    ESP_LOGI(TAG, "Destino: 0x%08X  Mensagem: %s", dst_addr, message);

    data_packet_t packet = {};
    packet.src_addr = node_id;
    packet.dst_addr = dst_addr;
    packet.protocol = 17;
    packet.src_port = 5000;
    packet.dst_port = 5000;
    packet.payload_len = (uint16_t)(strlen(message) + 1);
    strncpy((char*)packet.payload, message, sizeof(packet.payload) - 1);

    uint8_t buffer[sizeof(data_packet_t) + 1];
    buffer[0] = PACKET_TYPE_DATA;
    memcpy(&buffer[1], &packet, sizeof(data_packet_t));
    sdn_data_plane_receive(buffer, sizeof(buffer));

    ESP_LOGI(TAG, "Pacote injetado no Data Plane!");
    return 0;
}

static int cmd_stress_test(int argc, char **argv)
{
    int num_rules = 5;
    if (argc >= 2) {
        num_rules = atoi(argv[1]);
        if (num_rules > 20) num_rules = 20;
    }

    ESP_LOGI(TAG, "=== TESTE DE STRESS: %d regras ===", num_rules);

    for (int i = 0; i < num_rules; i++) {
        flow_entry_t rule = {};
        rule.match.src_addr = 0x00010000 + i;
        rule.match.dst_addr = 0x00020000 + i;
        rule.match.match_mask = MATCH_SRC_ADDR | MATCH_DST_ADDR;
        rule.action.type = ACTION_FORWARD;
        rule.action.next_hop = 0x00030000 + i;
        rule.priority = (uint8_t)(10 + i);
        rule.idle_timeout = FLOW_TIMEOUT_MS;
        rule.valid = true;

        ESP_LOGI(TAG, "Propondo regra %d/%d...", i + 1, num_rules);
        sdn_consensus_propose_change(&rule);
        vTaskDelay(pdMS_TO_TICKS(2000));
    }

    ESP_LOGI(TAG, "Stress test concluído!");
    return 0;
}

static int cmd_benchmark(int argc, char **argv)
{
    ESP_LOGI(TAG, "=== BENCHMARK ===");

    for (int i = 0; i < 30; i++) {
        flow_entry_t entry = {};
        entry.match.dst_addr = 0x10000000 + i;
        entry.match.match_mask = MATCH_DST_ADDR;
        entry.action.type = ACTION_FORWARD;
        entry.action.next_hop = 0x20000000;
        entry.priority = (uint8_t)i;
        entry.valid = true;
        sdn_flow_table_add_entry(&entry);
    }

    int64_t start = esp_timer_get_time();
    const int iterations = 10000;

    for (int i = 0; i < iterations; i++) {
        flow_match_t match = {};
        match.dst_addr = 0x10000000 + (i % 30);
        sdn_flow_table_lookup(&match, NULL);
    }

    int64_t elapsed = esp_timer_get_time() - start;
    float avg_us = (float)elapsed / iterations;

    ESP_LOGI(TAG, "%d lookups em %lld µs  |  média: %.2f µs/lookup", iterations, elapsed, avg_us);
    ESP_LOGI(TAG, "Capacidade estimada: ~%d pps", (int)(1000000.0f / avg_us));
    return 0;
}

static int cmd_clear_flows(int argc, char **argv)
{
    ESP_LOGW(TAG, "clear_flows: operação LOCAL sem consenso — use apenas para debug");
    ESP_LOGI(TAG, "Flow Table não implementada para reset local nesta versão.");
    return 0;
}

static int cmd_node_info(int argc, char **argv)
{
    ESP_LOGI(TAG, "=== INFORMAÇÕES DO NÓ ===");
    ESP_LOGI(TAG, "Node ID: 0x%06X", node_id);
    ESP_LOGI(TAG, "MAC: %02X:%02X:%02X:%02X:%02X:%02X",
             node_mac[0], node_mac[1], node_mac[2],
             node_mac[3], node_mac[4], node_mac[5]);
    ESP_LOGI(TAG, "Vizinhos: %d", mesh_network_get_neighbor_count());
    ESP_LOGI(TAG, "Flow Table Version: %u", sdn_flow_table_get_version());
    ESP_LOGI(TAG, "Heap livre: %d bytes", esp_get_free_heap_size());
    ESP_LOGI(TAG, "Heap mínimo: %d bytes", esp_get_minimum_free_heap_size());
    return 0;
}

static int cmd_allowlist_add(int argc, char **argv)
{
    if (argc < 2) {
        ESP_LOGI(TAG, "Uso: allow_add <AA:BB:CC:DD:EE:FF>");
        return 1;
    }
    uint8_t mac[6];
    if (sscanf(argv[1], "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx",
               &mac[0], &mac[1], &mac[2], &mac[3], &mac[4], &mac[5]) != 6) {
        ESP_LOGE(TAG, "MAC inválido. Use formato AA:BB:CC:DD:EE:FF");
        return 1;
    }
    mesh_network_add_allowed_neighbor(mac);
    return 0;
}

static int cmd_allowlist_enable(int argc, char **argv)
{
    mesh_network_enable_filter(true);
    ESP_LOGI(TAG, "Filtro de topologia ATIVADO");
    return 0;
}

static int cmd_allowlist_disable(int argc, char **argv)
{
    mesh_network_enable_filter(false);
    ESP_LOGI(TAG, "Filtro de topologia DESATIVADO");
    return 0;
}

static int cmd_local_rule(int argc, char **argv)
{
    if (argc < 3) {
        ESP_LOGI(TAG, "Uso: local_rule <dst_hex> <next_hop_hex> [prioridade]");
        ESP_LOGI(TAG, "Exemplo (Node A): local_rule D081E4 755EC0 90");
        return 1;
    }

    uint32_t dst_addr  = (uint32_t)strtoul(argv[1], NULL, 16);
    uint32_t next_hop  = (uint32_t)strtoul(argv[2], NULL, 16);
    uint8_t  priority  = (argc >= 4) ? (uint8_t)strtoul(argv[3], NULL, 10) : 100;

    flow_entry_t entry = {};
    entry.match.dst_addr   = dst_addr;
    entry.match.match_mask = MATCH_DST_ADDR;
    entry.action.type      = ACTION_FORWARD;
    entry.action.next_hop  = next_hop;
    entry.priority         = priority;
    entry.idle_timeout     = 600000;  // 10 min para o teste não expirar
    entry.valid            = true;

    uint32_t flow_id = sdn_flow_table_add_entry(&entry);
    if (flow_id != 0) {
        ESP_LOGI(TAG, "Regra local: dst=0x%06X → next_hop=0x%06X prio=%d (flow_id=0x%08X)",
                 (unsigned int)dst_addr, (unsigned int)next_hop,
                 (int)priority, (unsigned int)flow_id);
    } else {
        ESP_LOGE(TAG, "Falha ao instalar regra local (flow table cheia?)");
    }
    return 0;
}

// Tabela de nós conhecidos da bancada (id de 24 bits → MAC completo)
typedef struct { uint32_t id; uint8_t mac[6]; } known_node_t;
static const known_node_t KNOWN_NODES[] = {
    {0x77A6AC, {0x0C, 0xB8, 0x15, 0x77, 0xA6, 0xAC}},  // Nó A
    {0x755EC0, {0x40, 0x22, 0xD8, 0x75, 0x5E, 0xC0}},  // Nó B
    {0x5A50FC, {0xCC, 0xDB, 0xA7, 0x5A, 0x50, 0xFC}},  // Nó C
    {0xD081E4, {0xE0, 0xE2, 0xE6, 0xD0, 0x81, 0xE4}},  // Nó D
};

static void allow_node_by_id(uint32_t id)
{
    for (size_t i = 0; i < sizeof(KNOWN_NODES)/sizeof(KNOWN_NODES[0]); i++) {
        if (KNOWN_NODES[i].id == id) {
            mesh_network_add_allowed_neighbor(KNOWN_NODES[i].mac);
            return;
        }
    }
    ESP_LOGW(TAG, "Nó 0x%06X não está na tabela de nós conhecidos", (unsigned int)id);
}

// ── Aplicadores de topologia/rotas (usados pela CLI e pelo comando remoto) ──

static void apply_topo_chain(void)
{
    mesh_network_clear_allowed_neighbors();
    switch (node_id) {
        case 0x77A6AC: allow_node_by_id(0x755EC0); break;                              // A: B
        case 0x755EC0: allow_node_by_id(0x77A6AC); allow_node_by_id(0x5A50FC); break;  // B: A,C
        case 0x5A50FC: allow_node_by_id(0x755EC0); allow_node_by_id(0xD081E4); break;  // C: B,D
        case 0xD081E4: allow_node_by_id(0x5A50FC); break;                              // D: C
    }
    mesh_network_enable_filter(true);
    ESP_LOGI(TAG, "Topologia CADEIA (A-B-C-D) aplicada neste nó.");
}

static void apply_topo_diamond(void)
{
    mesh_network_clear_allowed_neighbors();
    switch (node_id) {
        case 0x77A6AC: allow_node_by_id(0x755EC0); allow_node_by_id(0x5A50FC); break;  // A: B,C
        case 0x755EC0: allow_node_by_id(0x77A6AC); allow_node_by_id(0xD081E4); break;  // B: A,D
        case 0x5A50FC: allow_node_by_id(0x77A6AC); allow_node_by_id(0xD081E4); break;  // C: A,D
        case 0xD081E4: allow_node_by_id(0x755EC0); allow_node_by_id(0x5A50FC); break;  // D: B,C
    }
    mesh_network_enable_filter(true);
    ESP_LOGI(TAG, "Topologia DIAMANTE (A=B/C, D=B/C) aplicada neste nó.");
}

static void apply_topo_partition(void)
{
    mesh_network_clear_allowed_neighbors();
    switch (node_id) {
        case 0x77A6AC: allow_node_by_id(0x755EC0); break;  // A: B
        case 0x755EC0: allow_node_by_id(0x77A6AC); break;  // B: A
        case 0x5A50FC: allow_node_by_id(0xD081E4); break;  // C: D
        case 0xD081E4: allow_node_by_id(0x5A50FC); break;  // D: C
    }
    mesh_network_enable_filter(true);
    ESP_LOGI(TAG, "Topologia PARTICAO {A,B}|{C,D} aplicada neste nó.");
}

static void install_fwd(uint32_t dst, uint32_t next, uint8_t prio)
{
    flow_entry_t e = {};
    e.match.dst_addr   = dst;
    e.match.match_mask = MATCH_DST_ADDR;
    e.action.type      = ACTION_FORWARD;
    e.action.next_hop  = next;
    e.priority         = prio;
    e.idle_timeout     = 600000;
    e.valid            = true;
    sdn_flow_table_add_entry(&e);
}

// Cada nó instala suas próprias rotas do CE1 (failover por prioridade).
static void apply_ce1_routes(void)
{
    switch (node_id) {
        case 0x77A6AC:  // A: D via B (prio 90) e via C (prio 70)
            install_fwd(0xD081E4, 0x755EC0, 90);
            install_fwd(0xD081E4, 0x5A50FC, 70);
            break;
        case 0x755EC0:  // B → D direto
        case 0x5A50FC:  // C → D direto
            install_fwd(0xD081E4, 0xD081E4, 100);
            break;
        default: break;  // D é destino, sem rota
    }
    ESP_LOGI(TAG, "Rotas do CE1 aplicadas neste nó.");
}

static int cmd_topo_chain(int argc, char **argv)     { apply_topo_chain();     return 0; }
static int cmd_topo_diamond(int argc, char **argv)   { apply_topo_diamond();   return 0; }
static int cmd_topo_partition(int argc, char **argv) { apply_topo_partition(); return 0; }

// ── Comando remoto pela malha ───────────────────────────────────────────────

static QueueHandle_t s_rcmd_queue = NULL;

void remote_cmd_init(void)
{
    s_rcmd_queue = xQueueCreate(8, sizeof(remote_cmd_t));
}

static void rcmd_apply(uint8_t cmd, int32_t arg)
{
    switch (cmd) {
        case RCMD_TOPO_DIAMOND:   apply_topo_diamond();   break;
        case RCMD_TOPO_PARTITION: apply_topo_partition(); break;
        case RCMD_TOPO_CHAIN:     apply_topo_chain();     break;
        case RCMD_CE1_ROUTES:     apply_ce1_routes();     break;
        case RCMD_MAS_THRESHOLD:  mas_agent_set_threshold("temp", arg); break;
        case RCMD_MAS_INJECT:     mas_sim_inject_state("temp", arg, 90); break;
        case RCMD_TOPO_FULL:
            mesh_network_clear_allowed_neighbors();
            mesh_network_enable_filter(false);
            ESP_LOGI(TAG, "Malha cheia (filtro OFF) aplicada neste nó.");
            break;
        case RCMD_FLOW_CLEAR:  sdn_flow_table_clear(); break;
        default: ESP_LOGW(TAG, "rcmd desconhecido: %d", (int)cmd); break;
    }
}

void remote_cmd_receive(const uint8_t *data, int len)
{
    if (!s_rcmd_queue || len < (int)sizeof(remote_cmd_t)) return;
    remote_cmd_t rc;
    memcpy(&rc, data, sizeof(rc));
    if (rc.type != PACKET_TYPE_REMOTE_CMD) return;
    xQueueSend(s_rcmd_queue, &rc, 0);
}

void remote_cmd_process(void)
{
    if (!s_rcmd_queue) return;
    remote_cmd_t rc;
    while (xQueueReceive(s_rcmd_queue, &rc, 0) == pdTRUE) {
        ESP_LOGI(TAG, "Comando remoto: cmd=%d arg=%d", (int)rc.cmd, (int)rc.arg);
        rcmd_apply(rc.cmd, rc.arg);
    }
}

void remote_cmd_broadcast(uint8_t cmd, int32_t arg)
{
    rcmd_apply(cmd, arg);  // aplica localmente
    remote_cmd_t rc = { PACKET_TYPE_REMOTE_CMD, cmd, arg };
    mesh_network_broadcast((const uint8_t *)&rc, sizeof(rc));  // e propaga
}

static int cmd_rcmd(int argc, char **argv)
{
    if (argc < 2) {
        ESP_LOGI(TAG, "Uso: rcmd <diamond|partition|chain|ce1|threshold|inject> [arg]");
        return 1;
    }
    const char *a = argv[1];
    int32_t arg = (argc >= 3) ? (int32_t)atoi(argv[2]) : 0;
    uint8_t code = 0;
    if      (!strcmp(a, "diamond")   || !strcmp(a, "1")) code = RCMD_TOPO_DIAMOND;
    else if (!strcmp(a, "partition") || !strcmp(a, "2")) code = RCMD_TOPO_PARTITION;
    else if (!strcmp(a, "chain")     || !strcmp(a, "3")) code = RCMD_TOPO_CHAIN;
    else if (!strcmp(a, "ce1")       || !strcmp(a, "4")) code = RCMD_CE1_ROUTES;
    else if (!strcmp(a, "threshold") || !strcmp(a, "5")) code = RCMD_MAS_THRESHOLD;
    else if (!strcmp(a, "inject")    || !strcmp(a, "6")) code = RCMD_MAS_INJECT;
    else if (!strcmp(a, "full")      || !strcmp(a, "7")) code = RCMD_TOPO_FULL;
    else if (!strcmp(a, "clear")     || !strcmp(a, "8")) code = RCMD_FLOW_CLEAR;
    else { ESP_LOGE(TAG, "rcmd desconhecido: %s", a); return 1; }

    remote_cmd_broadcast(code, arg);
    ESP_LOGI(TAG, "rcmd '%s' aplicado e propagado (arg=%d)", a, (int)arg);
    return 0;
}

extern "C" void telemetry_print(void)
{
    mesh_network_telemetry();
    // Linha final do ciclo — contém rx e heap, sinaliza ao dashboard que o ciclo acabou
    printf("[STAT] rx=%u heap=%u\n",
           (unsigned int)sdn_data_plane_get_rx_count(),
           (unsigned int)esp_get_free_heap_size());
}

// Monta e transmite a telemetria de gerência deste nó pela malha.
extern "C" void telemetry_broadcast(void)
{
    telemetry_packet_t t = {};
    t.type         = PACKET_TYPE_TELEMETRY;
    t.node_id      = node_id;
    t.flow_version = sdn_flow_table_get_version();
    t.filter_on    = mesh_network_filter_enabled() ? 1 : 0;
    t.rx_count     = sdn_data_plane_get_rx_count();
    t.heap_free    = esp_get_free_heap_size();

    neighbor_info_t nb[TELEM_MAX_NBR];
    uint8_t nc = mesh_network_get_neighbors(nb, TELEM_MAX_NBR);
    t.neighbor_count = nc;
    for (uint8_t i = 0; i < nc; i++) {
        t.nbrs[i].id   = nb[i].node_id;
        t.nbrs[i].hops = nb[i].hop_count;
    }

    flow_entry_t fe[TELEM_MAX_FLOWS];
    uint32_t fc = TELEM_MAX_FLOWS;
    sdn_flow_table_get_snapshot(fe, &fc);
    t.flow_count = (uint8_t)fc;
    for (uint32_t i = 0; i < fc; i++) {
        t.flows[i].dst      = fe[i].match.dst_addr;
        t.flows[i].next_hop = fe[i].action.next_hop;
        t.flows[i].action   = (uint8_t)fe[i].action.type;
        t.flows[i].priority = fe[i].priority;
        t.flows[i].pkts     = fe[i].packet_count;
    }

    t.mas_log_count = mas_agent_get_log_count();
    mas_decision_t d;
    if (mas_agent_get_last_decision(&d)) {
        t.has_decision = 1;
        t.mas_dec_id   = d.decision_id;
        t.mas_param    = d.action.action_param;
        t.mas_quorum   = d.quorum_size;
        strncpy(t.mas_action, d.action.action_type, sizeof(t.mas_action) - 1);
    }

    mesh_network_broadcast((const uint8_t *)&t, sizeof(t));
}

// Recebe telemetria de outro nó e reimprime na serial (modo coletor).
// Toda linha leva node=0x... para o dashboard rotear por nó de origem.
extern "C" void telemetry_relay_print(const uint8_t *data, int len)
{
    if (len < (int)sizeof(telemetry_packet_t)) return;
    telemetry_packet_t t;
    memcpy(&t, data, sizeof(t));
    if (t.type != PACKET_TYPE_TELEMETRY) return;

    printf("[RLY] node=0x%06X fv=%u filter=%u nbr=%u rx=%u heap=%u ft=%u mas=%u\n",
           (unsigned int)t.node_id, (unsigned int)t.flow_version,
           (unsigned int)t.filter_on, (unsigned int)t.neighbor_count,
           (unsigned int)t.rx_count, (unsigned int)t.heap_free,
           (unsigned int)t.flow_count, (unsigned int)t.mas_log_count);

    for (uint8_t i = 0; i < t.neighbor_count && i < TELEM_MAX_NBR; i++) {
        printf("[RLYNBR] node=0x%06X id=0x%06X hops=%u\n",
               (unsigned int)t.node_id, (unsigned int)t.nbrs[i].id,
               (unsigned int)t.nbrs[i].hops);
    }
    for (uint8_t i = 0; i < t.flow_count && i < TELEM_MAX_FLOWS; i++) {
        const char *act = (t.flows[i].action <= ACTION_MODIFY)
                          ? ACT_NAMES[t.flows[i].action] : "?";
        printf("[RLYFT] node=0x%06X dst=0x%08X act=%s nh=0x%06X prio=%u pkts=%u\n",
               (unsigned int)t.node_id, (unsigned int)t.flows[i].dst, act,
               (unsigned int)t.flows[i].next_hop, (unsigned int)t.flows[i].priority,
               (unsigned int)t.flows[i].pkts);
    }
    if (t.has_decision) {
        printf("[RLYMAS] node=0x%06X dec=%u action=%s param=%d quorum=%u\n",
               (unsigned int)t.node_id, (unsigned int)t.mas_dec_id,
               t.mas_action, (int)t.mas_param, (unsigned int)t.mas_quorum);
    }
}

static int cmd_topology(int argc, char **argv)
{
    mesh_network_print_topology();
    return 0;
}

static int cmd_help(int argc, char **argv)
{
    ESP_LOGI(TAG, "=== COMANDOS DISPONÍVEIS ===");
    ESP_LOGI(TAG, "  stats                      - Estatísticas do sistema");
    ESP_LOGI(TAG, "  node_info                  - MAC, vizinhos, flow table");
    ESP_LOGI(TAG, "  topology                   - Tabela de topologia + histórico");
    ESP_LOGI(TAG, "  install_rule <dst>         - Instala regra via consenso");
    ESP_LOGI(TAG, "  send_packet <dst> [msg]    - Envia pacote de teste");
    ESP_LOGI(TAG, "  stress_test [N]            - N propostas de consenso");
    ESP_LOGI(TAG, "  benchmark                  - 10k lookups de flow table");
    ESP_LOGI(TAG, "  clear_flows                - Limpa Flow Table (sem consenso)");
    ESP_LOGI(TAG, "  allow_add <MAC>            - Adiciona MAC à allowlist");
    ESP_LOGI(TAG, "  allow_on                   - Ativa filtro de topologia");
    ESP_LOGI(TAG, "  allow_off                  - Desativa filtro de topologia");
    ESP_LOGI(TAG, "  topo_chain                 - Allowlist em cadeia A-B-C-D");
    ESP_LOGI(TAG, "  topo_diamond               - Allowlist em diamante (CE1)");
    ESP_LOGI(TAG, "  topo_partition             - Particao {A,B}|{C,D} (CE2)");
    ESP_LOGI(TAG, "  rcmd <cmd> [arg]           - Configura TODOS via malha (diamond/partition/chain/ce1/threshold/inject)");
    ESP_LOGI(TAG, "  local_rule <dst> <next> [prio] - Regra de forwarding local");
    ESP_LOGI(TAG, "  help                       - Esta mensagem");
    return 0;
}

void register_demo_commands(void)
{
    const esp_console_cmd_t cmds[] = {
        { "stats",       "Estatísticas do sistema",       NULL, cmd_stats,           NULL },
        { "node_info",   "Informações do nó",             NULL, cmd_node_info,       NULL },
        { "topology",    "Tabela de topologia e histórico", NULL, cmd_topology,      NULL },
        { "install_rule","Instala regra via consenso",    NULL, cmd_install_rule,    NULL },
        { "send_packet", "Envia pacote de teste",         NULL, cmd_send_packet,     NULL },
        { "stress_test", "Teste de stress do consenso",  NULL, cmd_stress_test,     NULL },
        { "benchmark",   "Benchmarks de flow table",      NULL, cmd_benchmark,       NULL },
        { "clear_flows", "Limpa Flow Table local",        NULL, cmd_clear_flows,     NULL },
        { "allow_add",   "Adiciona MAC à allowlist",      NULL, cmd_allowlist_add,   NULL },
        { "allow_on",    "Ativa filtro de topologia",     NULL, cmd_allowlist_enable, NULL },
        { "allow_off",   "Desativa filtro de topologia",  NULL, cmd_allowlist_disable,NULL },
        { "topo_chain",  "Allowlist em cadeia A-B-C-D",   NULL, cmd_topo_chain,      NULL },
        { "topo_diamond","Allowlist em diamante (CE1)",   NULL, cmd_topo_diamond,    NULL },
        { "topo_partition","Particao {A,B}|{C,D} (CE2)",  NULL, cmd_topo_partition,  NULL },
        { "rcmd",        "Comando remoto p/ todos via malha", NULL, cmd_rcmd,        NULL },
        { "local_rule",  "Instala regra de forwarding local", NULL, cmd_local_rule,  NULL },
        { "help",        "Lista comandos",                NULL, cmd_help,            NULL },
    };

    for (size_t i = 0; i < sizeof(cmds)/sizeof(cmds[0]); i++) {
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    }

    ESP_LOGI(TAG, "Comandos registrados. Digite 'help' para ver a lista.");
}

extern "C" void console_task(void *pvParameters)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    esp_console_dev_uart_config_t uart_config = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();

    ESP_ERROR_CHECK(esp_console_new_repl_uart(&uart_config, &repl_config, &repl));
    register_demo_commands();

    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "╔════════════════════════════════════╗");
    ESP_LOGI(TAG, "║   SDN Mesh ESP32 - Console Demo   ║");
    ESP_LOGI(TAG, "╚════════════════════════════════════╝");

    ESP_ERROR_CHECK(esp_console_start_repl(repl));
    vTaskDelete(NULL);
}
