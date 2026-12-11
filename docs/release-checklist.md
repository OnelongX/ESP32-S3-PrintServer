# 发布 Checklist

## 一、发布前

1. 版本号：`CMakeLists.txt` 的 `set(PROJECT_VER "...")` 已更新；
2. 跑 preflight：

   ```powershell
   powershell -ExecutionPolicy Bypass -File tools/preflight.ps1
   ```

   期望：`static / host USB/IP / normal build / USBIP build / tray build /
   web unit tests / web type check / OTA sign+verify` 全 PASS，
   QEMU 视环境；
3. 可选强化：
   - `-E2e`：`web/tests/e2e.mjs`（headless Chrome）；
   - `-HostFull`：`tools/run_tests.sh` 完整 host 套件；
   - `-QemuFull`：`qemu_selftest.sh` 完整 QEMU（需要 bash + qemu）；
4. 发布包一致性：

   ```powershell
   powershell -ExecutionPolicy Bypass -File tools/check-release.ps1
   ```

   期望：`RELEASE CHECK PASSED for <ver>`；
5. 文档版本与固件版本一致（README / FLASHING / 两份 Word）；
6. 设备刷机/OTA 需要用户授权；串口刷 `app` 到 `0x20000` 保留 NVS。

## 二、发布物

- `release-<ver>/firmware/OnePrint-<ver>-full.bin`（16 MB，`0x0`）
- `release-<ver>/firmware/OnePrint-<ver>.app.bin`（`0x20000`）
- `release-<ver>/ota/OnePrint-<ver>.espota`（签名 OTA）
- `windows/OnePrintTray.exe`、安装器、README
- 两份 Word（刷机教程 / 普通用户升级指南）
- `SHA256SUMS.txt`
- 服务包：上面全部 + CH343 驱动 + Espressif Flash Download Tool +
  `docs/*.md`

## 三、已知限制（不要对客户承诺）

1. **Windows WIA/TWAIN 经 USB/IP 不支持**（`docs/usbip-wia-limitation.md`）；
2. **Canon MG2580S + usbip-win2 会蓝屏**，禁止 USB/IP 挂载
   （`docs/usbip-win2-canon-bsod.md`，托盘已守护）；
3. **Canon MG2580S ESP32 本地扫描不可靠**：`StartJob` 超时或
   `read_image` bulk IN `USB_TRANSFER_STATUS_ERROR`
   （`docs/canon-mg2580s-scan-issue.md`）；
4. **Canon MG2580S 打印**：缺墨时不出纸，换墨后重测；
5. **USB/IP 明文、无 ACL**，只用于可信 LAN（`docs/usbip-security.md`）；
6. **AirUSB 自动发现未验证**（`airusb=none`，需防火墙放行后复测）；
7. Brother MFC-7470D：USB/IP 打印正常、本地扫描已验证可用；WIA/TWAIN 经 USB/IP 未闭环；Canon MG2580S 不建议 USB/IP（提醒，不禁止）。完整矩阵见 `docs/usbip-compatibility.md`。

## 发布说明必须包含

- 固件版本、构建 commit、构建模式（MODE / USBIP）；
- 测试数量（web / server / firmware / preflight）；
- OTA 包 SHA256；
- 已验证机型与未验证机型；
- 已知限制（WIA、Canon、USB/IP 安全）；
- 云端 OTA 验收状态（见 `docs/cloud-ota-acceptance.md`）。

## 四、发布后

1. 打 tag 并 push：

   ```powershell
   git tag -a v<ver> -m "OnePrint <ver>"
   git push origin main
   git push origin v<ver> --force
   ```

2. 设备验证：`/update/status`、`/api/state`、打印/扫描；
3. 刷新服务包与 SHA；
4. 如遇 GitHub 443 中断，重试 push，保留本地 tag。
