# USB/IP 与局域网安全说明

从 0.4.46 起，普通硬件固件在 MODE=normal 下默认启动 USB/IP，已保存的关闭设置会保留。可在工作台的设备设置中关闭虚拟 USB。旧的 USBIP=1 专用构建会禁用云端 CUPS 回退。

## 1. USB/IP 的信任模型

- USB/IP 线路（TCP 3240）是 **明文**，不含 TLS，也没有管理员身份认证。
- 按当前部署决定，USB/IP **不启用 ACL**（访问 allowlist 保持关闭）。这意味着同一网段内能连上 3240 的主机都可以尝试导入打印机/扫描仪。
- 因此 USB/IP 只应部署在 **可信局域网**（家庭、办公室内网），不要暴露到公网或不可信访客网络。

## 2. 设备端保护

- USB/IP 导出与本地 USB 打印/扫描是 **互斥** 的：导出期间本地任务不会同时占用设备。
- 扫描仪中断（`0x86`）与打印机中断（`0x81`）只在 USB/IP 会话内转发。
- OTA 写入、重启、BOOT 维护门会覆盖 USB/IP 导入/清理状态，升级期间不会接受新的导入。

## 3. 可选的 LAN token

`.env` 中的 `LAN_TOKEN` 默认为空（关闭）。设置后：

- `/update`、`/update/signed`、`/scan/last`、`/scan/stream.jpg`、`/scan/cancel` 需要 `X-Print-Token` 或 `Authorization: Bearer <token>`；
- 使用 `tools/signed_ota.py` 上传时加 `--token <token>`；
- token 只保护这些接口，**不改变** USB/IP 明文与无 ACL 的事实。

## 4. 配网热点

- 首次配网热点名为 `OnePrint-Setup-XXXXXX`，默认密码是 **`12345678`**（公开初始值）。
- 配网完成后请在设备管理页修改热点密码；修改后下一次热点启动生效。
- 配网热点与局域网服务不同时提供，热点关闭后才会启动 9100/631/mDNS/USB/IP。

## 5. OTA

- `/update/signed` 使用 ESPSIGN1 + P-256 签名，设备只接受 **严格更新版本** 且签名匹配的包；
- 生产签名私钥是 Windows 当前用户不可导出的 CNG 密钥，不在仓库内；`src/ota_public_key.inc` 只是公钥；
- `/update`（浏览器 OTA）需要设备本地 BOOT 键生成的一次性 8 位码，仅 UART 显示，120 秒有效，最多 5 次尝试；
- 不要在不可信网络开放 OTA；升级过程中不要断电。

## 6. 云端（可选）

- 云端同步使用 HTTPS + bearer token，`server/oneprint-*` 与设备端 `cloud_control` 配对；
- 不启用云端时设备完全本地运行，不依赖外网。

## 7. 建议

1. 只把设备放在可信 LAN；
2. 需要限制写入接口时设置 `LAN_TOKEN`；
3. 配网后立即修改 `12345678` 热点密码；
4. 不要把 3240/80/631 端口映射到公网；
5. Windows 厂商 WIA/TWAIN 经 USB/IP 仍未验证，客户扫描优先用本地网页/手机。
