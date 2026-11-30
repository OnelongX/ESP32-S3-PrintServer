#include "wifi_ipv4.h"

esp_err_t wifi_ipv4_apply(esp_netif_t *netif, const wifi_setup_network_t *cfg, const char *hostname)
{
    esp_err_t err = esp_netif_set_hostname(netif, *cfg->hostname ? cfg->hostname : hostname);
    if (err != ESP_OK) return err;
    err = esp_netif_dhcpc_stop(netif);
    if (err != ESP_OK && err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) return err;
    if (!cfg->static_ip)
        return esp_netif_dhcpc_start(netif); // also clears any stale static address and DNS

    const esp_netif_ip_info_t ip = {
        .ip.addr = esp_ip4addr_aton(cfg->ip),
        .netmask.addr = esp_ip4addr_aton(cfg->mask),
        .gw.addr = esp_ip4addr_aton(cfg->gateway),
    };
    esp_netif_dns_info_t dns = {.ip.type = ESP_IPADDR_TYPE_V4,
                                .ip.u_addr.ip4.addr = *cfg->dns ? esp_ip4addr_aton(cfg->dns) : ip.gw.addr};
    err = esp_netif_set_ip_info(netif, &ip);
    return err == ESP_OK ? esp_netif_set_dns_info(netif, ESP_NETIF_DNS_MAIN, &dns) : err;
}
