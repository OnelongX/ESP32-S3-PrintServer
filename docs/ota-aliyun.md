# 阿里云加速固件下载

设备 OTA 的下载地址由固件里的 `OTA_HOST` 决定，默认等于 `HOST`（`https://oneprint.cloud`）。
把它指向阿里云 CDN/OSS 加速域名即可加速，无需改协议。

> 逐步配置手册见 `docs/aliyun-cdn-setup.md`。

## 固件侧

```c
#ifndef OTA_HOST
#define OTA_HOST HOST
#endif
```

OTA 下载走：

```
GET <OTA_HOST>/ota/v1/esp32s3-n16r8/<sha256>.espota
```

- 只影响 OTA 大文件；poll、诊断、目录仍走 `HOST`；
- 默认不配置时行为与之前完全一致；
- 切换方式：编译参数或 `local_config.h` 覆盖 `OTA_HOST`。

## 方案 A：不备案（海外加速）

```
OSS 新加坡 Bucket（与服务器同区）
  └─ 自定义域名 ota.oneprint.cloud（海外 bucket 通常不需备案）
       └─ 阿里云 CDN「全球（不含中国大陆）」
            └─ 设备 OTA_HOST=https://ota.oneprint.cloud
```

- 中国大陆用户走香港/新加坡/日本节点；
- 不需要 ICP。

## 方案 B：备案后最佳

```
备案域名（如 ota.oneprint.cn）
  └─ 阿里云 CDN「中国大陆」+ 海外节点
       └─ 源站：新加坡服务器或 OSS 新加坡
```

- 国内节点最快；
- 需要 ICP 备案。

## CDN 配置要点

| 项 | 值 |
|---|---|
| 缓存 `/ota/v1/*` | 365 天，忽略参数（内容按 sha256 命名） |
| 缓存 `/catalog/v1/*` | 365 天 |
| 其他路径 | 不缓存 |
| 回源 Host | `oneprint.cloud` |
| HTTPS | 阿里云免费证书或自有证书 |
| Range 回源 | 开启（支持续传） |

## 对象存储

- Bucket：新加坡，开启传输加速；
- 路径与现有接口一致：`ota/v1/esp32s3-n16r8/<sha256>.espota`；
- 公共读、只允许 GET，写入只经服务器。

## 验证

```bash
# 源站
curl -o /dev/null -w 'dns=%{time_namelookup} tls=%{time_appconnect} total=%{time_total} speed=%{speed_download}\n' \
  https://oneprint.cloud/ota/v1/esp32s3-n16r8/<sha256>.espota
# CDN
curl -o /dev/null -w 'dns=%{time_namelookup} tls=%{time_appconnect} total=%{time_total} speed=%{speed_download}\n' \
  https://ota.oneprint.cloud/ota/v1/esp32s3-n16r8/<sha256>.espota
```

对比 `time_total` 与 `speed_download`，并在 `curl -v` 里确认命中 CDN（响应头带 `Via`/`X-Cache`）。

## 注意

- 设备不跟随 302，所以必须用 CNAME/同域，不能靠重定向；
- 设备 TLS 依赖 ESP-IDF 证书链，阿里云 CDN 的证书需为公共 CA 签发；
- `.espota` 约 2.2 MB，60 秒超时；弱网环境可同时把超时放宽到 180 秒（需另改固件）。
