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
# OTA packages are several MiB and must survive a slow client or a short
# upstream stall. Keep the small JSON/file routes on the shared 15 s timeout,
# but allow up to 60 s between reads for the immutable package stream.
location ^~ /ota/v1/ {
    proxy_pass http://127.0.0.1:18764;
    proxy_http_version 1.1;
    proxy_set_header Connection "";
    proxy_hide_header X-Powered-By;
    proxy_connect_timeout 3s;
    proxy_read_timeout 60s;
    proxy_send_timeout 60s;
    gzip off;
}

location ^~ /api/v1/device/ {
    access_log off;
    error_log /dev/null crit;
    proxy_cache off;
    proxy_intercept_errors off;
    include /etc/nginx/oneprint-api-proxy.inc;
}
