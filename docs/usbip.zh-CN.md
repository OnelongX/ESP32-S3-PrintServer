# 虚拟 USB（USB/IP，实验性）

OnePrint 可以把直接接到 ESP32-S3 的 USB 打印一体机导出给一台电脑。电脑安装 USB/IP 虚拟控制器后，尝试用原厂打印和扫描驱动访问设备。这不是 TCP 9100，也不会给 iPhone 增加 USB/IP 支持。

普通固件的工作台、AirPrint、RAW 和 eSCL 可协调 USB 打印与扫描；USB/IP 透传的是 USB 请求而不是打印/扫描作业，不参与普通固件的作业排队。

## 启用和恢复

1. 先在可信局域网中试用；不要把 TCP 3240 映射到公网。USB/IP 流量不加密，也不支持账号或 PIN。IP/MAC 名单只能做局域网访问限制，不能代替身份认证。
2. 先修改配网热点的默认密码，然后在设备端长按 BOOT 约 6 秒进入配网。打开配网页的「设备访问控制」，为测试电脑添加 IP 或同二层网络的 MAC，**在同一条规则里同时勾选打印和扫描，并启用白名单**。可给电脑配置 DHCP 地址保留。USB/IP 只接受来自设备 Wi-Fi 所在 IPv4 子网的连接。为了防止局域网用户自行给自己放行，启用 USB/IP 后工作台的白名单只读，修改要回到配网热点。
3. 保持本地 `.env` 的 `MODE=normal`。建议使用 ESP-IDF 6.1 构建验收版；旧 USB Host 库没有端点数据切换位复位接口，不能完成 `CLEAR_HALT` 恢复。在 Windows 的 ESP-IDF 环境中，从仓库根目录运行以下命令，构建实验版，不需要改动 `.env` 的 `USBIP` 项：

   ```powershell
   powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools/build-n16r8.ps1 -UsbIp
   ```

   产物为 `build-usbip/usb_host_probe.bin`。其他方式构建时可在 `.env` 中设置 `USBIP=1`。写入固件并完成 Wi-Fi 配网后，USB/IP 监听 TCP `3240`。恢复普通模式时，使用 `USBIP=0` 并且**不加 `-UsbIp`** 重新构建更新（默认产物 `build/usb_host_probe.bin`）。若通过签名 OTA 来回切换，每次更新都必须提高数字版本号；同版本或降级不会通过正常签名 OTA 校验。

## Windows 验证

使用 [usbip-win2](https://github.com/vadimgrn/usbip-win2) 的客户端；优先使用适合系统架构的签名版本，不需要为了这个项目关闭 Windows 的驱动签名保护。下面的 `192.168.1.50` 换成 ESP32 当前的 IPv4 地址：

```powershell
usbip.exe list -r 192.168.1.50
usbip.exe attach -r 192.168.1.50 -b 1-1
usbip.exe port
usbip.exe detach -p <端口号>
```

先检查 USB/IP 列表和设备管理器里的厂商/产品 ID，再测试原厂驱动的状态读取、单页打印和原厂扫描。Linux 客户端可用对应的 `usbip list` / `attach` / `detach` 命令，加上系统要求的 `vhci_hcd` 支持。测试失败时先记录是列表、挂载、驱动启动还是打印/扫描失败；不要把整台设备识别成功等同于打印或扫描可用。

## 首版边界

- 一个直接连接的全速 USB 打印设备、一个客户端、一个设备配置。支持控制、批量和中断传输；单个请求最多 64 KiB，不支持等时传输、USB 集线器下的设备和远端发起的根端口复位。断开后固件尝试重新枚举；如果没有恢复，重新插拔打印机 USB 线。进行中的控制传输若无法取消，隧道会断开。
- 在 USB/IP 模式下，**同一个 USB 一体机不再供 AirPrint、TCP 9100、网页扫描使用**，即使电脑没有挂载也是如此。用工作台另行配置的网络打印机和网络 eSCL 扫描目标不受 USB 独占影响；配网和 OTA 仍保留，挂载期间需先断开客户端再更新。
- 已通过固件构建、协议测试和模拟 USB 控制器的会话测试（挂载、分块传输、并行端点和取消）。这些测试不是实机兼容性证明。Brother MFC-7360、MFC-7470D、Canon MG2580S 的 Windows 原厂驱动挂载、真实出纸和原厂扫描尚未验收。
