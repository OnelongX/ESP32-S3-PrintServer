proxy_pass http://127.0.0.1:18764;
proxy_http_version 1.1;
proxy_set_header Connection "";
proxy_hide_header X-Powered-By;
proxy_connect_timeout 3s;
proxy_read_timeout 15s;
gzip off;
