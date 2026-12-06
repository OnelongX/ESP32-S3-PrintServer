# OnePrint 设备授权下载设计

**日期：** 2026-12-06

## 目标

让已登记的 ESP32-S3 设备通过独立随机令牌，按精确 USB 型号读取 OnePrint 私有适配器清单和匹配的 `.dl` 固件。未登记、撤销、跨型号或令牌错误的请求统一返回 404；公开 API 继续显示 `artifact:null`，不公开客户/厂商文件。

## 方案

设备首次初始化时在 NVS `printer_fw_auth/token_v1` 保存 32 字节随机令牌。令牌只在受 LAN 管理认证保护的本地授权接口中显示，云请求只通过 HTTPS `Authorization: Bearer <hex-token>` 发送。设备仍先使用本地缓存；只有明确开启在线匹配、没有有效缓存且连接的是受支持冷启动型号时才访问私有 API。

服务端私有目录包含设备登记表、按设备签名的私有适配器 envelope 和非 Web 根目录的固件文件。登记表只存令牌 SHA-256、设备状态、允许的 VID/PID 及固定相对路径。Node API 逐请求读取/校验登记表，检查 Bearer 令牌、型号和内容地址；响应 `Cache-Control: no-store`、`Vary: Authorization`，不允许 CORS。登记使用离线 CLI，令牌不写入仓库、URL 或日志。

## 接口

- 设备本地 `GET /api/printer-fw/authorization`：需要现有 LAN Bearer 口令和 OnePrint 管理请求头，返回设备令牌；不访问公网。
- 私有清单 `GET /api/v1/device/adapters/03f0-<pid>.json`。
- 私有固件 `GET /api/v1/device/firmware/v1/<sha256>.dl`。
- 私有接口的失败、未知路径和不匹配均为无内容 404；私有成功响应禁止共享缓存。

## 安全与兼容

令牌不可撤销地写入固件或源代码；撤销通过服务端登记表完成，重新登记生成新设备令牌。设备继续验证签名、有效期、精确 VID/PID、长度、SHA-256、revision 单调性及完整下载。OTA、9100、USB/IP、公开适配器和公开 OTA 路径不改变。

## 验收

测试覆盖：正确令牌成功；缺失/错误/撤销/跨型号为 404；私有响应不缓存且不带 CORS；公开 artifact 仍为 null；设备发送 Authorization；已有缓存不发请求；断网、超长、重定向、签名/型号/哈希错误继续拒绝。测试通过后仅部署 API 和私有库存，不刷机、不重启设备。
