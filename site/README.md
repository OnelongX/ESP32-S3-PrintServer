# OnePrint 中文推广官网

这是独立的静态站，不是设备端工作台，不参与固件构建。

## 预览与发布

- 从项目根目录运行 `python -m http.server 8000 --bind 127.0.0.1 --directory site`，访问 `http://127.0.0.1:8000/#tools`。请使用本地 HTTP 服务，直接双击 HTML 会影响模块加载。
- 发布时，将 `site/` 作为静态站根目录，原样上传到支持 HTTPS 的静态托管服务。保持 JavaScript 模块的 MIME 类型正确，允许当前源使用 Web Serial。默认稳定版通过 HTTPS 读取 oneprint.cloud 上的公开清单和签名包。
- 域名确定后，可补 `canonical`、`og:url`，并添加采用公网绝对地址的 `og:image`。不要使用设备管理地址作为官网地址。

## 内容维护

- `index.html`：产品介绍、机型与验证状态、安装指南、FAQ。改兼容状态时请与仓库的中文 README 和实测记录同步。
- `style.css`：官网视觉和响应式布局。`site.js` 只控制小屏导航和浏览器内的队列演示，不发送作业或读取设备数据。串口工具按需加载本站打包的 esptool-js，第三方许可随包提供。
- `assets/bridge.svg`：连接示意图，不代表量产外观。`prototype.jpg`、`workbench.jpg` 来自仓库的 `docs/IMG_3538.jpeg` 和 `docs/screenshot-workbench.png`，展示开发原型和早期工作台。

## 首页设备工具

- 在线刷机使用桌面 Chrome 或 Edge 的 Web Serial。只接受标准 ESP32-S3-N16R8 的已签名 `.espota`，支持官网稳定版和本地文件。用户确认后检查芯片、闪存、PSRAM 和安全配置。刷机写入应用、引导程序、分区表并重置 OTA 启动选择，不整片擦除。旧分区布局可能不同，请先备份，已安装设备优先用 OTA。
- 调试以 115200 打开 UART，最近 32,768 个字符保存在当前页。日志可清空或手工保存。刷机和监视不能同时占用串口。
- 首次配网在手机连接 OnePrint 热点后打开 `http://192.168.4.1/`。已入网设备可输入局域网 IPv4 或 `.local` 名称，进入设备自身的 `/setup`、`/update`、`/usb-diagnostics.html` 或工作台。配网和 OTA 安装由设备页面完成。官网不会收集密码或上传串口日志。
- 更新工具时先完成标准 N16R8 构建，再到 `tools/site-flasher` 执行 `npm ci` 和 `npm run build`。生成静态引导资源、公开验签密钥、浏览器模块与许可证。发布时只需上传完整 `site/`。
- 安装项目 web 测试依赖后，在项目根目录运行 `node web/tests/site-tools.mjs`。可设 `BROWSER_EXE`、`ONEPRINT_SITE_OTA`（本地正式签名包绝对路径）和 `ONEPRINT_SHOTS`（截图目录）。设置 `ONEPRINT_LIVE_OTA=1` 会额外读取公开稳定版并验签。串口及写入均为模拟，测试不操作硬件。
