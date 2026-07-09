#ifndef TASKS_CONFIG_H
#define TASKS_CONFIG_H

#include "freertos/FreeRTOS.h"   // tskIDLE_PRIORITY

#ifdef __cplusplus
extern "C" {
#endif

// Prioridades das tasks do firmware SDN Mesh.
// Consenso é a mais alta: precisa fechar rodadas antes que os planos
// de controle/dados ajam sobre a topologia acordada.
#define CONTROL_PLANE_PRIORITY      (tskIDLE_PRIORITY + 4)
#define CONSENSUS_PRIORITY          (tskIDLE_PRIORITY + 5)
#define DATA_PLANE_PRIORITY         (tskIDLE_PRIORITY + 3)
#define TOPOLOGY_DISCOVERY_PRIORITY (tskIDLE_PRIORITY + 2)
#define CONSOLE_PRIORITY            (tskIDLE_PRIORITY + 1)
#define MAS_AGENT_PRIORITY          (tskIDLE_PRIORITY + 3)

// Tamanho de pilha (em words) de cada task.
#define CONTROL_PLANE_STACK_SIZE    4096
#define CONSENSUS_STACK_SIZE        4096
#define DATA_PLANE_STACK_SIZE       4096
#define TOPOLOGY_STACK_SIZE         3072
#define CONSOLE_STACK_SIZE          6144
#define MAS_AGENT_STACK_SIZE        4096

#ifdef __cplusplus
}
#endif

#endif // TASKS_CONFIG_H
