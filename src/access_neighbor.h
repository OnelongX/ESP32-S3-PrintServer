#pragma once

#include "access_control.h"

bool access_mac_valid(const uint8_t mac[ACCESS_MAC_SIZE]);
bool access_neighbor_mac(const access_address_t *peer, const access_address_t *local,
                         uint32_t peer_scope, uint32_t local_scope, uint8_t mac[ACCESS_MAC_SIZE]);
