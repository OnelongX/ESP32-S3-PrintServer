# OnePrint 中文推广官网

这是独立的静态站，不是设备端工作台，不参与固件构建。

## 预览与发布

- 从项目根目录运行 `python -m http.server 8000 --bind 127.0.0.1 --directory site`，访问 `http://127.0.0.1:8000/#tools`。请使用本地 HTTP 服务，直接双击 HTML 会影响模块加载。
- 首次部署时将 `site/assets/` 中的图片放在站点的 `assets/` 路径。使用下方的 CDN 发布步骤部署入口、样式和脚本。保持 JavaScript 模块的 MIME 类型正确，允许当前源使用 Web Serial。默认稳定版通过 HTTPS 读取 oneprint.cloud 上的公开清单和签名包。
- 域名确定后，可补 `canonical`、`og:url`，并添加采用公网绝对地址的 `og:image`。不要使用设备管理地址作为官网地址。

## 内容维护

- `index.html`：产品介绍、机型与验证状态、安装指南、FAQ。改兼容状态时请与仓库的中文 README 和实测记录同步。
- `style.css`：官网视觉和响应式布局。`site.js` 只控制小屏导航和浏览器内的队列演示，不发送作业或读取设备数据。串口工具按需加载本站打包的 esptool-js，第三方许可随包提供。
- `assets/bridge.svg`：连接示意图，不代表量产外观。`prototype.jpg`、`workbench.jpg` 来自仓库的 `docs/IMG_3538.jpeg` 和 `docs/screenshot-workbench.png`，展示开发原型和早期工作台。

## 首页设备工具

- 在线刷机使用桌面 Chrome 或 Edge 的 Web Serial。只接受标准 ESP32-S3-N16R8 的已签名 `.espota`，支持官网稳定版和本地文件。用户确认后检查芯片、闪存、PSRAM 和安全配置。刷机写入应用、引导程序、分区表并重置 OTA 启动选择，不整片擦除。旧分区布局可能不同，请先备份，已安装设备优先用 OTA。
- 官网页面从签名包中取出应用写到 `0x20000`，配套的引导程序和分区表来自同一次标准构建，分别写到 `0x0` 和 `0x8000`。将 `0xf000` 起的 8 KiB 启动选择区复位为全 FF。分段写入不等于恢复出厂设置。不要把应用 .bin 或 16 MiB 的 full.bin 当签名包上传。
- 首页按钮打开设备工具弹窗。刷机控制台显示签名校验、硬件识别、写入进度和重启请求，最多保留 240 行。刷机及串口选择期间禁止关闭弹窗。刷机成功后自动显示配网助手，仍需确认设备实际启动并选择配网方式。
- 调试以 115200 打开 UART，最近 32,768 个字符保存在当前页。日志可清空或手工保存。刷机和监视不能同时占用串口。
- 首屏「立即配网」或 `/#wifi-setup` 打开配网助手。手机先连 OnePrint 或 OnePrintHP 热点，保持连接后扫描助手中的二维码或直接打开 `http://192.168.4.1/setup`。成功页会显示内网 IP，可在同一 Wi-Fi 打开工作台。
- 电脑 USB 配网需使用支持 [串口协议](../docs/COM.md) 的固件和 UART 数据口。选择串口后可按需扫描附近网络或手动输入。标准版 0.5.9 已集成该协议，旧固件无响应时请使用热点配网。切换网络可能会重启，助手仅在设备明确要求重启且重新进入配网状态后补交一次。串口断开请重新连接确认结果。
-已入网设备可输入局域网 IPv4 或 `.local` 名称，进入设备自身的 `/setup`、`/update`、`/usb-diagnostics.html` 或工作台。Wi-Fi 密码只通过本机串口或设备本地页面发送给设备，官网不上传密码和串口日志。不要在配网工具页引入第三方统计脚本。
- 更新工具时先完成标准 N16R8 构建，再到 `tools/site-flasher` 执行 `npm ci` 和 `npm run build`。生成静态引导资源、公开验签密钥、浏览器模块与许可证。
- 安装项目 web 测试依赖后，在项目根目录运行 `node web/tests/site-tools.mjs`。可设 `BROWSER_EXE`、`ONEPRINT_SITE_OTA`（本地正式签名包绝对路径）和 `ONEPRINT_SHOTS`（截图目录）。设置 `ONEPRINT_LIVE_OTA=1` 会额外读取公开稳定版并验签。同时指定 `ONEPRINT_SITE_OTA` 和 `ONEPRINT_SITE_FULL`（同版本 16 MiB 全量镜像绝对路径），可比较模拟空白板写入结果与标准全量镜像的 SHA-256。串口及写入均为模拟，测试不操作硬件。

## CDN 发布

1. 在仓库根目录运行 `node tools/site-flasher/package-site.mjs build/site-<本次发布编号>`，输出目录须是新目录。工具只生成两个 HTML 和配套的 JS、CSS、配网二维码和第三方许可。其他图片保留在原路径，更新图片时使用新文件名并同步更新引用。
2. 先部署生成的 `assets/ui-<内容摘要>/`，验证所有模块可读后再替换 `compatibility.html` 和 `index.html`。保留旧目录和历史无版本文件，供旧页面与回滚使用。切勿用删除同步覆盖站点根目录。
3. ESA 边缘和浏览器规则建议让 `/`、`/index.html` 和 `/compatibility.html` 不缓存或每次重新验证，`/assets/ui-*` 可长期缓存。不要将静态缓存规则应用于管理、设备接口或 OTA 清单。已有旧 HTML 缓存时只刷新上述入口 URL。
