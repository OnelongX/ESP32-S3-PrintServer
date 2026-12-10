# 阿里云 OSS + CDN 配置手册（固件下载加速）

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
