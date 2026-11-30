#include "access_neighbor.h"

#include <string.h>

#include "lwip/etharp.h"
#include "lwip/netif.h"
#include "lwip/tcpip.h"
#if LWIP_IPV6
#include "lwip/priv/nd6_priv.h"
#endif

bool access_mac_valid(const uint8_t mac[ACCESS_MAC_SIZE])
{
    static const uint8_t zero[ACCESS_MAC_SIZE] = {0};
    return !(mac[0] & 1) && memcmp(mac, zero, sizeof(zero)) != 0;
}

typedef struct {
    const access_address_t *peer, *local;
    uint32_t peer_scope, local_scope;
    uint8_t mac[ACCESS_MAC_SIZE];
    bool found;
} lookup_t;

#if LWIP_ARP
static const uint8_t *lookup4(struct netif *netif, const ip4_addr_t *peer)
{
    const ip4_addr_t *gateway = netif_ip4_gw(netif), *entry;
    struct eth_addr *eth, *router;
    if (ip4_addr_isany_val(*netif_ip4_netmask(netif)) ||
        !ip4_addr_netcmp(peer, netif_ip4_addr(netif), netif_ip4_netmask(netif)) ||
        ip4_addr_cmp(peer, gateway) || ip4_addr_cmp(peer, netif_ip4_addr(netif)) ||
        ip4_addr_isbroadcast(peer, netif) || etharp_find_addr(netif, peer, &eth, &entry) < 0)
        return NULL;
    // Also reject a known gateway MAC returned by proxy ARP.
    if (!ip4_addr_isany_val(*gateway) && etharp_find_addr(netif, gateway, &router, &entry) >= 0 &&
        !memcmp(router->addr, eth->addr, ACCESS_MAC_SIZE)) return NULL;
    return eth->addr;
}
#endif

#if LWIP_IPV6
static bool on_link6(struct netif *netif, const ip6_addr_t *peer)
{
    if (ip6_addr_islinklocal(peer)) return true;
    for (unsigned i = 0; i < LWIP_ND6_NUM_PREFIXES; ++i)
        if (prefix_list[i].netif == netif && prefix_list[i].invalidation_timer &&
            ip6_addr_net_eq(peer, &prefix_list[i].prefix)) return true;
    for (unsigned i = 0; i < LWIP_IPV6_NUM_ADDRESSES; ++i)
        if (ip6_addr_isvalid(netif_ip6_addr_state(netif, i)) && netif_ip6_addr_isstatic(netif, i) &&
            ip6_addr_net_eq(peer, netif_ip6_addr(netif, i))) return true;
    return false;
}

static const uint8_t *lookup6(struct netif *netif, const ip6_addr_t *peer)
{
    if (!on_link6(netif, peer)) return NULL;
    const uint8_t *mac = NULL;
    // Read only the exact neighbor, not lwIP's route/next-hop lookup, which
    // may return the router. Keep the lwIP private-table dependency here.
    for (unsigned i = 0; i < LWIP_ND6_NUM_NEIGHBORS; ++i) {
        const struct nd6_neighbor_cache_entry *n = &neighbor_cache[i];
        if (n->netif != netif || !ip6_addr_eq(&n->next_hop_address, peer)) continue;
        if (!n->isrouter && (n->state == ND6_REACHABLE || n->state == ND6_STALE ||
                             n->state == ND6_DELAY || n->state == ND6_PROBE)) mac = n->lladdr;
        break;
    }
    for (unsigned i = 0; mac && i < LWIP_ND6_NUM_NEIGHBORS; ++i) {
        const struct nd6_neighbor_cache_entry *n = &neighbor_cache[i];
        if (n->netif == netif && n->isrouter && n->state > ND6_INCOMPLETE &&
            !memcmp(mac, n->lladdr, ACCESS_MAC_SIZE)) return NULL;
    }
    return mac;
}
#endif

static void lookup_on_core(void *data)
{
    lookup_t *q = data;
    const uint8_t *mac = NULL;
    unsigned matches = 0;
    struct netif *netif;
    // Binding to the socket's destination address prevents a cached entry
    // on another interface (e.g. an active SoftAP) from granting access.
    NETIF_FOREACH(netif) {
        if (!netif_is_up(netif) || !netif_is_link_up(netif) || netif->hwaddr_len != ACCESS_MAC_SIZE)
            continue;
#if LWIP_ARP
        if (q->peer->family == 4) {
            ip4_addr_t local, peer;
            memcpy(&local.addr, q->local->bytes, 4);
            if (!ip4_addr_cmp(&local, netif_ip4_addr(netif))) continue;
            if (++matches > 1) return; // ambiguous destination
            memcpy(&peer.addr, q->peer->bytes, 4);
            if (netif->flags & NETIF_FLAG_ETHARP) mac = lookup4(netif, &peer);
        }
#endif
#if LWIP_IPV6
        if (q->peer->family == 6) {
            unsigned index = netif_get_index(netif);
            if ((q->local_scope && q->local_scope != index) || (q->peer_scope && q->peer_scope != index)) continue;
            ip6_addr_t local = {0}, peer = {0};
            memcpy(local.addr, q->local->bytes, 16);
            unsigned i = 0;
            while (i < LWIP_IPV6_NUM_ADDRESSES && (!ip6_addr_isvalid(netif_ip6_addr_state(netif, i)) ||
                   !ip6_addr_zoneless_eq(&local, netif_ip6_addr(netif, i)))) ++i;
            if (i == LWIP_IPV6_NUM_ADDRESSES) continue;
            if (++matches > 1) return;
            memcpy(peer.addr, q->peer->bytes, 16);
            ip6_addr_assign_zone(&peer, IP6_UNICAST, netif);
            mac = lookup6(netif, &peer);
        }
#endif
    }
    if (mac && access_mac_valid(mac)) {
        memcpy(q->mac, mac, sizeof(q->mac));
        q->found = true;
    }
}

bool access_neighbor_mac(const access_address_t *peer, const access_address_t *local,
                         uint32_t peer_scope, uint32_t local_scope, uint8_t mac[ACCESS_MAC_SIZE])
{
    lookup_t q = {.peer = peer, .local = local, .peer_scope = peer_scope, .local_scope = local_scope};
    // TCP handshake normally populates the neighbor cache; do not actively
    // probe from a job handler or allow a missing cache entry to pass.
    if (tcpip_callback_wait(lookup_on_core, &q) != ERR_OK || !q.found) return false;
    memcpy(mac, q.mac, sizeof(q.mac));
    return true;
}
