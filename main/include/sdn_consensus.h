#ifndef SDN_CONSENSUS_H
#define SDN_CONSENSUS_H

#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "sdn_flow_table.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MAX_PENDING_PROPOSALS   8
#define CONSENSUS_TIMEOUT_MS    2000
#define MAX_RETRY_ATTEMPTS      3
#define QUORUM_PERCENTAGE       51

typedef enum {
    MSG_PREPARE,
    MSG_PROMISE,
    MSG_ACCEPT,
    MSG_ACCEPTED,
    MSG_COMMIT,
    MSG_NACK
} consensus_msg_type_t;

typedef struct {
    uint8_t type;
    uint32_t proposal_num;
    uint32_t node_id;
    uint32_t flow_id;
    flow_entry_t flow_entry;
    uint32_t table_version;
} __attribute__((packed)) consensus_msg_t;

typedef struct {
    uint32_t proposal_num;
    uint32_t flow_id;
    flow_entry_t proposed_entry;
    bool active;
    uint64_t start_time;
    uint8_t promise_count;
    uint8_t accepted_count;
    uint8_t retry_count;
    bool is_proposer;
} proposal_state_t;

typedef struct {
    uint32_t node_id;
    uint32_t next_proposal_num;
    uint32_t highest_promised;
    proposal_state_t proposals[MAX_PENDING_PROPOSALS];
    QueueHandle_t msg_queue;
    SemaphoreHandle_t mutex;
} consensus_module_t;

esp_err_t sdn_consensus_init(uint32_t node_id);
void sdn_consensus_process(void);
void sdn_consensus_receive(const uint8_t *data, int len);
esp_err_t sdn_consensus_propose_change(const flow_entry_t *entry);
void sdn_consensus_check_timeouts(void);
uint8_t sdn_consensus_get_quorum(void);

#ifdef __cplusplus
}
#endif

#endif // SDN_CONSENSUS_H
