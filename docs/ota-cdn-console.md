# OTA CDN 配置清单（阿里云 CDN + 万网 DNS）

目标：设备从 `https://ota.oneprint.cloud/ota/v1/...` 下载固件，走 CDN 而不是直连新加坡 ECS。

源站已就绪：

- `oneprint.cloud` 的 nginx 已有 `location ^~ /ota/v1/`；
- 证书覆盖 `oneprint.cloud` / `www.oneprint.cloud`；
- 固件构建已支持 `-OtaHost 'https://ota.oneprint.cloud'`，编译进 `OTA_HOST`。

## 1. 阿里云 CDN 添加域名

控制台 → CDN → 域名管理 → 添加域名：

| 字段 | 值 |
|---|---|
| 加速域名 | `ota.oneprint.cloud` |
| 业务类型 | 下载加速 |
| 源站类型 | 源站域名 |
| 源站地址 | `oneprint.cloud` |
| 端口 | HTTPS 443 |
| 回源 Host | `oneprint.cloud`（**关键**，不能是 `ota.oneprint.cloud`） |

## 2. HTTPS 证书

同一页面 → HTTPS 配置：

- 选择「免费证书」为 `ota.oneprint.cloud` 申请（或上传已有证书）；
- 开启强制 HTTPS。

> 回源走 `oneprint.cloud`，源站证书已覆盖该域名，不需要给 `ota` 再签一张。

## 3. 缓存规则

缓存配置：

- `/ota/v1/` → 缓存 7 天，忽略参数；
- 其它路径 → 不缓存。

## 4. DNS（万网，同一控制台）

云解析 → `oneprint.cloud` → 添加记录：

```
主机记录: ota
记录类型: CNAME
记录值:   <CDN 域名详情页给出的 CNAME>
```

## 5. 验证（在服务器或本机执行）

```bash
nslookup ota.oneprint.cloud
curl -sI https://ota.oneprint.cloud/ota/v1/esp32s3-n16r8/<sha>.espota | head -5
curl -s -o /dev/null -w 'code=%{http_code} size=%{size_download} time=%{time_total}s speed=%{speed_download}\n' \
  https://ota.oneprint.cloud/ota/v1/esp32s3-n16r8/<sha>.espota
```

预期：`200`、完整大小、速度明显高于直连（直连约 2 MB/s 从 PC，设备侧约 7–12 KB/s；CDN 应让设备侧接近其 TLS 上限）。

## 6. 固件与测试

```powershell
pwsh tools/build-n16r8.ps1 -UsbIp -OtaHost 'https://ota.oneprint.cloud'
# 签名、发布、创建云 OTA 任务，观察设备 /update/status
```

注意：

- 当前设备在 0.3.166；用 `-Version 0.3.168` 构建 CDN 版本，先局域网 OTA 刷入，再云 OTA 到 0.3.169；
- 若 CDN 回源 404，检查回源 Host 是否为 `oneprint.cloud`；
- 若设备仍慢，说明瓶颈在设备 TLS 而不是 RTT，需要另做传输优化。

## 实际生效的源站改动（2026-12-11）

`/etc/nginx/conf.d/oneprint-ota.conf` 增加 `ota.oneprint.cloud` 的 80/443 server 块：

- 复用 `/etc/nginx/ssl/oneprint.cloud/fullchain.pem`；
- `include /etc/nginx/oneprint-api-locations.inc`（含 `/ota/v1/`）；
- 其余路径 404。

没有它，ESA 回源 Host 为 `ota.oneprint.cloud` 时会落到默认站点并返回 404。