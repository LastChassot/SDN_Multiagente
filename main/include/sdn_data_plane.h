#ifndef SDN_DATA_PLANE_H
#define SDN_DATA_PLANE_H

#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t src_mac[6];
    uint8_t dst_mac[6];
    uint32_t src_addr;
    uint32_t dst_addr;
    uint16_t src_port;
    uint16_t dst_port;
    uint8_t protocol;
    uint16_t payload_len;
    uint8_t payload[256];
} __attribute__((packed)) data_packet_t;

esp_err_t sdn_data_plane_init(uint32_t node_id);
void sdn_data_plane_process(void);
void sdn_data_plane_receive(const uint8_t *data, int len);
uint32_t sdn_data_plane_get_rx_count(void);

#ifdef __cplusplus
}
#endif

#endif // SDN_DATA_PLANE_H
