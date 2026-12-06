# Include in OnePrint's HTTPS server block, not the HTTP or default vhost.
location ^~ /api/v1/adapters/ {
    include /etc/nginx/oneprint-api-proxy.inc;
}
location ^~ /api/v1/ota/ {
    include /etc/nginx/oneprint-api-proxy.inc;
}
location ^~ /firmware/v1/ {
    include /etc/nginx/oneprint-api-proxy.inc;
}
location ^~ /ota/v1/ {
    include /etc/nginx/oneprint-api-proxy.inc;
}
