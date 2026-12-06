# OnePrint 中文推广官网

这是独立的静态站，不是设备端工作台，不参与固件构建。

## 预览与发布

- 双击 `index.html` 即可离线预览（GitHub 文档链接需要联网）。也可运行 `python -m http.server 8000 --bind 127.0.0.1 --directory site`，从浏览器访问 `http://127.0.0.1:8000/`。
- 发布时，将 `site/` 作为静态站根目录，原样上传到支持 HTTPS 的静态托管服务。无需安装依赖、运行构建、部署 API 或开放任何 OnePrint 设备端口。支持部署到站点子路径。
- 官方域名为 [`https://oneprint.cloud/`](https://oneprint.cloud/)。页面已配置 `canonical` 与 `og:url`；如后续加入分享图，使用该域名下的公网绝对地址，不要使用设备管理地址。

## 内容维护

- `index.html`：产品介绍、机型与验证状态、安装指南、FAQ。改兼容状态时请与仓库的中文 README 和实测记录同步。
- `style.css`：官网视觉和响应式布局。`site.js` 只控制小屏导航和浏览器内的队列演示，不发送作业或读取设备数据。站点不加载第三方脚本、字体或分析服务。
- `assets/bridge.svg`：连接示意图，不代表量产外观。`prototype.jpg`、`workbench.jpg` 来自仓库的 `docs/IMG_3538.jpeg` 和 `docs/screenshot-workbench.png`，展示开发原型和早期工作台。
