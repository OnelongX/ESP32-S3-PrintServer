# 阿里云 OSS + CDN 配置手册（固件下载加速）

> 上线前请对照 `docs/aliyun-cdn-checklist.md`。

目标：

```
设备 GET https://ota.oneprint.cloud/ota/v1/esp32s3-n16r8/<sha256>.espota
  └─ 阿里云 CDN（国内/海外节点）→ OSS 新加坡 Bucket
```

前置：一个可用域名（`oneprint.cloud` 或备案后的 `oneprint.cn` 子域），以及阿里云账号。

## 一、创建 OSS Bucket

控制台 → 对象存储 OSS → Bucket 列表 → 创建 Bucket：

| 项 | 值 |
|---|---|
| Bucket 名称 | `oneprint-ota`（全局唯一） |
| 地域 | 新加坡（`oss-ap-southeast-1`） |
| 读写权限 | 公共读 |
| 版本控制 | 关闭 |
| 传输加速 | 建议开启 |

上传固件，保持与接口一致的路径：

```bash
# 用 ossutil（安装后 ossutil config 填 AK/SK，AK 不要外发）
ossutil cp -r release-0.3.156/ota/OnePrint-0.3.156.espota \
  oss://oneprint-ota/ota/v1/esp32s3-n16r8/<sha256>.espota
```

文件名必须是 `.espota` 的 SHA-256（服务器 `ota` 命令里给的就是它）。

## 二、绑定自定义域名

OSS → Bucket → 域名管理 → 绑定域名：`ota.oneprint.cloud`

- 海外 Bucket 绑定自定义域名通常**不需要 ICP 备案**；
- 开启 HTTPS，上传/申请证书；
- 按提示到 DNS 添加 CNAME（指向 Bucket 的外网 Endpoint）。

> 中国大陆节点加速必须 ICP 备案；没备案就只能用「全球（不含中国大陆）」。

## 三、CDN 加速

阿里云 CDN → 域名管理 → 添加域名：

| 项 | 值 |
|---|---|
| 加速域名 | `ota.oneprint.cloud` |
| 业务类型 | 下载加速 |
| 加速区域 | 全球（不含中国大陆）/ 中国大陆（需备案） |
| 源站类型 | OSS 域名 |
| 源站地址 | `oneprint-ota.oss-ap-southeast-1.aliyuncs.com` |
| 回源 Host | `ota.oneprint.cloud` |
| 端口 | 443 |

缓存配置 → 添加规则：

| 路径 | 缓存时间 | 忽略参数 |
|---|---|---|
| `/ota/v1/*` | 365 天 | 是 |
| `/catalog/v1/*` | 365 天 | 是 |

HTTPS：上传证书，强制跳转 HTTPS。

DNS：把 `ota.oneprint.cloud` 的 CNAME 改为 CDN 分配的 `*.cdn.aliyuncs.com`。

## 四、验证

```bash
# 直连 OSS
curl -o /dev/null -w 'dns=%{time_namelookup} tls=%{time_appconnect} total=%{time_total} speed=%{speed_download}\n' \
  https://oneprint-ota.oss-ap-southeast-1.aliyuncs.com/ota/v1/esp32s3-n16r8/<sha256>.espota

# 走 CDN
curl -o /dev/null -w 'dns=%{time_namelookup} tls=%{time_appconnect} total=%{time_total} speed=%{speed_download}\n' \
  https://ota.oneprint.cloud/ota/v1/esp32s3-n16r8/<sha256>.espota
```

- 响应头应出现 `Via`、`X-Cache: HIT`（第二次请求）；
- 第一次 MISS、第二次 HIT 即缓存生效；
- 确认 `Content-Length` 与文件大小一致（设备要求精确长度）。

## 五、切固件

固件已支持独立 OTA 域名：

```c
#ifndef OTA_HOST
#define OTA_HOST HOST
#endif
```

编译时覆盖：

```
-DOTA_HOST=\"https://ota.oneprint.cloud\"
```

或在 `src/local_config.h` 加：

```c
#define OTA_HOST "https://ota.oneprint.cloud"
```

然后发一版固件（建议 0.3.157）。

## 六、CLI 参考（可选）

```bash
# 安装并配置（AK 只填在本机配置里）
aliyun configure
ossutil config

# 创建 Bucket（新加坡）
ossutil mb oss://oneprint-ota --region oss-ap-southeast-1

# 上传
ossutil cp <本地 espota> oss://oneprint-ota/ota/v1/esp32s3-n16r8/<sha256>.espota

# 添加 CDN 域名
aliyun cdn AddCdnDomain --DomainName ota.oneprint.cloud --CdnType download \
  --Sources '[{"type":"oss","content":"oneprint-ota.oss-ap-southeast-1.aliyuncs.com"}]'
```

CLI 参数以控制台实际指引为准；配置完成后用第四节的 `curl` 验证。

## 注意

- 设备不跟随 302，必须 CNAME/同域，不能靠重定向；
- 证书必须公共 CA 签发（ESP-IDF 证书链）；
- OTA 超时 60 秒，弱网可另改固件放宽；
- 源站只存 `.espota` 和目录文件，控制 API 仍留在新加坡服务器。

## 方案 1：主域走 CDN（零证书采购、零固件改动）

现有 `oneprint.cloud` 用的是 Let's Encrypt 证书（覆盖 `oneprint.cloud`、`www.oneprint.cloud`），
直接把 CDN 架在这个域名上即可，**不用买证书、不用改固件**。

### 前提

- `oneprint.cloud` 的 DNS 能在阿里云改解析；
- 服务器上的证书与私钥：`/etc/letsencrypt/live/oneprint.cloud/fullchain.pem`、`privkey.pem`。

### 步骤

1. **添加 CDN 域名**
   - 阿里云 CDN → 域名管理 → 添加域名；
   - 加速域名：`oneprint.cloud`；
   - 业务类型：全站加速（或下载加速）；
   - 源站类型：源站域名/IP，填新加坡服务器；
   - 回源 Host：`oneprint.cloud`，端口 443。

2. **上传现有证书**
   - HTTPS 配置 → 证书来源「自定义」；
   - 证书内容：`fullchain.pem`；私钥：`privkey.pem`；
   - 开启强制 HTTPS 跳转。

3. **缓存规则**

   | 路径 | 缓存 | 忽略参数 |
   |---|---|---|
   | `/ota/v1/*` | 365 天 | 是 |
   | `/catalog/v1/*` | 365 天 | 是 |
   | `/api/*`、`/update/*` | 不缓存 | — |
   | 其他 | 不缓存 | — |

4. **切 DNS**
   - CDN 会分配一个 `*.cdn.aliyuncs.com` 的 CNAME；
   - 把 `oneprint.cloud` 的解析改成这个 CNAME（阿里云 DNS 可一键）；
   - 切换前先确认源站接受 Host 头为 `oneprint.cloud` 的回源请求。

5. **验证**
   - 设备 `/api/state`、`/update/status` 正常；
   - `curl -I https://oneprint.cloud/ota/v1/esp32s3-n16r8/<sha>.espota` 第一次 MISS、第二次 HIT；
   - 设备 OTA 仍成功（URL 不变，`OTA_HOST` 默认等于 `HOST`）。

### 注意

- **Let's Encrypt 续期**：每 90 天续期后要同步更新 CDN 证书；可在续期脚本里调阿里云 CDN 证书 API，或手动上传；
- 回源流量会走 CDN → 新加坡，源站带宽压力下降；
- poll/诊断等 POST 不缓存，延迟多几十毫秒；
- 以后想把大文件完全离源站，再升级到 OSS + `ota.` 子域（方案 2/3 的证书）。
## 自动同步：Let's Encrypt 续期后推送证书到 CDN

脚本：`tools/aliyun-cdn-cert.sh`（在源站服务器上跑，不要在本地 Windows 跑）。

### 一次性准备

1. 阿里云 RAM 创建一个专用用户，只授权 CDN 证书接口：

   ```json
   {
     "Version": "1",
     "Statement": [
       { "Effect": "Allow", "Action": ["cdn:SetCdnDomainSSLCertificate"], "Resource": "*" }
     ]
   }
   ```

2. 服务器安装并配置 aliyun CLI：

   ```bash
   curl -fsSL https://aliyuncli.alicdn.com/aliyun-cli-linux-latest-amd64.tgz | tar xz
   sudo mv aliyun /usr/local/bin/
   aliyun configure --mode AK   # 填 RAM 用户的 AK/SK，只存在本机
   ```

3. 手动跑一次验证：

   ```bash
   sudo DOMAIN=oneprint.cloud bash tools/aliyun-cdn-cert.sh
   ```

   控制台确认 CDN 证书已更新，`curl -I` 无证书告警。

### 挂到 certbot 续期钩子

```bash
sudo install -m 755 tools/aliyun-cdn-cert.sh /usr/local/bin/aliyun-cdn-cert.sh
sudo mkdir -p /etc/letsencrypt/renewal-hooks/deploy
sudo tee /etc/letsencrypt/renewal-hooks/deploy/aliyun-cdn.sh >/dev/null <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
DOMAIN=oneprint.cloud CDN_DOMAIN=oneprint.cloud /usr/local/bin/aliyun-cdn-cert.sh
EOF
sudo chmod 755 /etc/letsencrypt/renewal-hooks/deploy/aliyun-cdn.sh
```

之后 `certbot renew` 成功续期时会自动推送新证书到 CDN。

### 验证

```bash
# 证书有效期
openssl s_client -connect oneprint.cloud:443 -servername oneprint.cloud </dev/null 2>/dev/null \
  | openssl x509 -noout -dates -subject

# 强制续期一次，确认钩子执行（会消耗一次 LE 配额，谨慎）
sudo certbot renew --force-renewal --dry-run
```

### 注意

- 脚本会把私钥作为命令行参数传给 aliyun CLI，进程列表里会短暂可见；只在单租户源站上使用；
- `privkey.pem` 权限必须是 `600`，脚本会检查；
- RAM 用户只给 `cdn:SetCdnDomainSSLCertificate`，不要用主账号 AK；
- 如果 CDN 证书更新失败，续期本身仍成功，但 CDN 会继续用旧证书；看 certbot 日志和 CDN 控制台。