#ifndef REMOTE_CMD_H
#define REMOTE_CMD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Comando remoto de gerência: um nó cabeado faz broadcast de um comando
// e cada nó SE AUTOCONFIGURA pelo próprio node_id. Permite rodar os
// estudos de caso com apenas 1–2 cabos (os demais nós só na energia).
// Passa POR CIMA do gate de allowlist (plano de gerência) para que a
// reconfiguração de topologia chegue a todos independente do filtro atual.

enum {
    RCMD_TOPO_DIAMOND   = 1,
    RCMD_TOPO_PARTITION = 2,
    RCMD_TOPO_CHAIN     = 3,
    RCMD_CE1_ROUTES     = 4,  // cada nó instala suas rotas do CE1
    RCMD_MAS_THRESHOLD  = 5,  // arg = limiar de temp
    RCMD_MAS_INJECT     = 6,  // arg = leitura injetada
    RCMD_TOPO_FULL      = 7,  // malha cheia (filtro off) — p/ MAS
    RCMD_FLOW_CLEAR     = 8,  // zera a flow table do nó
};

typedef struct {
    uint8_t type;  // PACKET_TYPE_REMOTE_CMD
    uint8_t cmd;  // RCMD_*
    int32_t arg;
} __attribute__((packed)) remote_cmd_t;

// Cria a fila interna — chamar uma vez no boot, antes das tasks.
void remote_cmd_init(void);

// Recebido do recv_cb (Wi-Fi) — só enfileira, não bloqueia.
void remote_cmd_receive(const uint8_t *data, int len);

// Drena a fila e aplica — chamar de uma task (topology, a cada 2s).
void remote_cmd_process(void);

// Aplica localmente e faz broadcast — chamado pelo comando de console.
void remote_cmd_broadcast(uint8_t cmd, int32_t arg);

#ifdef __cplusplus
}
#endif

#endif  // REMOTE_CMD_H
