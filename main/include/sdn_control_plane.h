#ifndef SDN_CONTROL_PLANE_H
#define SDN_CONTROL_PLANE_H

#include <stdint.h>
#include "sdn_data_plane.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t sdn_control_plane_init(uint32_t node_id);
void sdn_control_plane_process(void);
void sdn_control_plane_receive(const uint8_t *data, int len);
void sdn_control_plane_handle_packet(const data_packet_t *packet);

#ifdef __cplusplus
}
#endif

#endif // SDN_CONTROL_PLANE_H
