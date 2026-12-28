# 开发、测试和发布

使用 Node.js 24、Python 3 和 ESP-IDF 6.1。目标为 esp32s3，使用组件管理器锁定的 mDNS、USB 和 cJSON。先激活 ESP-IDF 环境，再从项目根目录执行。

```sh
npm --prefix web ci
python -X utf8 package.py
idf.py -DIDF_TARGET=esp32s3 build
```

本机验证时复制原 sdkconfig 到 build/sdkconfig.idf6 并向 idf.py 传入该文件的绝对路径作为 SDKCONFIG，避免覆盖原 5.5.3 配置。切换 SDK 版本时使用独立构建目录。固件镜像在 build/OnePrintHP.bin。它是应用分区镜像，不能直接作为工厂合并镜像或签名升级包使用。

每次修改 web/src、main/index.html、main/panel.js、plugin.js 或 encode.js 后重新执行 package.py 并构建固件。脚本将 Svelte 工作台连同 HP 控件打包为 main/web.gz。PDF 渲染器继续由设备上的 /pdf.mjs 和 /worker.mjs 按需提供。

## 接口

工作台通过 web/src/lib/device.svelte.ts 接收 HP 页面客户端的状态和任务事件。凭据与设备通信留在原客户端。浏览器快速模式按 A4 生成 2480 × 3508 栅格，标准模式直接绘制 4960 × 7016。两者生成 1 bpp 页面。高清模式按 1200 × 600 dpi 分条绘制，去掉左右各 192、上下各 96 像素的边距，生成 9536 × 6824 位图，ZjStream 逻辑宽度 4768，2 bpp。设备端核对页记录与 USB 机型。网页每批携带首次读取的 X-Print-Generation。每页提交到 /print 后，必须在 /state 的 webResults 中找到本页票据才继续。系统原生打印仍走 IPP。

系统打印按 USB ID 选择队列。仅 HP 1020 系列接收 1200 dpi 正方形像素输入，纵向保边降采样。IPP 任务由核 0 解码，核 1 处理 JBIG，若无法创建任务或分配行队列则单核处理。USB 主机任务独占两只 4096 字节传输缓冲区，第二只不足时回退到同步发送。启动文件、CUPS 和扫码打印沿用独立的发送逻辑。/state 中 lastJob 只记录所有页面 USB 发送成功的系统打印任务，lastDpi 和 lastBpp 对应末页。convert_ms 按总耗时扣除等待网络和队列的时间估算，usb_ms 与此值可能重叠。

## 本机回归

```sh
npm --prefix web run check
npm --prefix web test
npm --prefix web run test:hp
node tests/web.cjs
node tests/panel.cjs
python -X utf8 tests/regressions.py
```

浏览器测试使用本机 Edge，可通过 BROWSER_CHANNEL 选择其他已安装的 Chromium 通道。测试拦截所有请求，使用内存中的模拟设备。首页和手机预览保存在 web/test-results。C 语言测试需要安装 GCC 或兼容编译器。

Linux 可在不连接打印机的情况下单独验证 IPP 与编码一致性。

~~~sh
cc -O2 -Wall -Wextra -Werror main/ipp.c main/drivers/hp1020/raster.c main/drivers/hp1020/jbig_ar.c -o tests/server
python3 tests/hd_ipp.py
bash tests/large.sh
~~~

macOS 需 Command Line Tools、CUPS 的 ipptool 和样例、Python 3、Node 20 或以上。执行 `bash tests/check.sh`。可传本地 1020 插件文件路径测试提取，测试仅在回环地址 127.0.0.1:18632 启动模拟服务。

- 检查 IEEE 1284 字段、异常长度和型号白名单。网页脚本解析与控件引用测试。
- 覆盖 Get-Printer-Attributes、Print-Job、Create-Job / Send-Document、URF、PWG、单色及非法输入。
- 比较参考 ZjStream 与浏览器、C 编码结果。软件测试无法证明真实打印质量和设备稳定性。
- 实机回归包括首次导入、打印机冷启动、手机照片、电脑多页、弱网、拔插及打印中升级互斥。V2.3 还需测试签名正确与错误、传输中断和更新后首次启动。

## 发布

```bash
# V2.4，使用新输出目录，私钥必须放在仓库外
python tools/release.py --out ../dist --key /path/to/private.pem
```

脚本默认按 Git 索引文件名从工作区读取源码。先核对新增文件已纳入索引，或用 --source-list 提供核准过的 NUL 分隔相对路径清单。生成后自动比对 OTA、工厂镜像、安装 ZIP 与源码 ZIP。请保留原签名密钥以支持已有设备升级。

本版升级包采用 OnePrint ESPSIGN1 格式，包含 140 字节的签名头和原始 ESP 应用镜像。版本、镜像大小、ESP 镜像末尾的 SHA-256 摘要和 P-256 签名必须匹配。签名公钥为 main/ota_public_key.inc。私钥应由发布者单独保管。在线更新只接受更新版本和 esp32-oneprinthp-n16r8 目标。手动上传允许同版本恢复，镜像工程名必须为 OnePrintHP。旧 PB23OTA1 包不兼容。

## 串口与云转换回归

`npm --prefix web run test:hp` 会验证从 HP 本地发送切换到 CUPS 时必须确认本次任务，检查发送页数及文件名，并以模拟串口验证两种固件的配网流程。串口表单测试可运行 `gcc -Imain tests/setup.c main/wifi_setup_form.c -o build/setup-test` 后执行生成的程序。串口助手和指令说明见 [COM.md](COM.md)。

云端匹配仅使用 OnePrint 的 register、poll、cups 和 cups/receipt 接口。扫码打印须单独开启授权，使用独立任务和回执。生产联调需要有效的设备绑定、网络和已审核机型，不能用模拟结果代替实际出纸验收。
