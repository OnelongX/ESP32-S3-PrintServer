# In the enclosing http context, define once before loading this include:
# limit_req_zone $binary_remote_addr zone=oneprint_register:1m rate=30r/m;
location = /api/v1/control/register {
    access_log off;
    limit_req zone=oneprint_register burst=15 nodelay;
    limit_req_status 429;
    proxy_cache off;
    client_max_body_size 2;
    proxy_pass http://127.0.0.1:18766;
    proxy_http_version 1.1;
    proxy_set_header Connection "";
    proxy_connect_timeout 3s;
    proxy_read_timeout 5s;
    gzip off;
}
location = /api/v1/control/cups {
    access_log off;
    proxy_cache off;
    client_max_body_size 2m;
    client_body_buffer_size 2m;
    proxy_max_temp_file_size 0;
    proxy_request_buffering off;
    proxy_buffering off;
    proxy_pass http://127.0.0.1:18766;
    proxy_http_version 1.1;
    proxy_set_header Connection "";
    proxy_connect_timeout 3s;
    proxy_read_timeout 55s;
    gzip off;
}
location ^~ /api/v1/control/ {
    access_log off;
    proxy_cache off;
    client_max_body_size 16k;
    proxy_pass http://127.0.0.1:18766;
    proxy_http_version 1.1;
    proxy_set_header Connection "";
    proxy_connect_timeout 3s;
    proxy_read_timeout 15s;
    gzip off;
}
location ^~ /control/ {
    proxy_pass http://127.0.0.1:18766;
    proxy_cache off;
}
# The device fetches the signed printer catalog without the control Bearer.
location ^~ /catalog/v1/ {
    access_log off;
    proxy_cache off;
    client_max_body_size 1k;
    proxy_pass http://127.0.0.1:18766;
    proxy_http_version 1.1;
    proxy_set_header Connection "";
    proxy_connect_timeout 3s;
    proxy_read_timeout 15s;
    gzip off;
}
