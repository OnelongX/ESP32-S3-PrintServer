# OnePrint 和 OnePrintHP 串口配网

用 Chrome 或 Edge 打开随项目提供的串口助手，关闭正在占用 COM 的其他程序。UART0 使用 115200 波特、8N1，无流控。请求为 UTF-8 单行，使用 LF 或 CRLF 结束。每次发送一条，收到回复后再发下一条。普通启动日志可忽略。

| 请求 | 返回 |
| --- | --- |
| `POST /setup/scan` | 202 开始或正在扫描，429 表示间隔不足 5 秒，503 设备暂不可用 |
| `GET /setup/scan-status` | 200，state 为 pending、busy、ready 或 error。networks 中含 ssid、rssi、secure，HP 另含 supported |
| `POST /setup/connect ssid=Lab+WiFi&password=` | 303 表示已提交，400 表示表单无效，409 表示忙。已联网的 OnePrint 可先返回 202，设备重启进入配网模式后需重新提交一次，助手会自动处理 |
| `GET /setup/result` 或 `HEAD /setup/result` | 202 表示正在连接，200 返回当前状态，成功时 state 为 online 且 ip 为工作台地址。idle 为未配置，error 为连接失败，HP 的 recovered 表示已恢复原网络 |

回复形如 `ONEPRINT 200 {"state":"idle","ip":"0.0.0.0","reason":0,"setup":true}`。前缀和状态码之后是 JSON。setup 表示当前能否配网。仅 HP 返回底层 reason。请求行应短于 512 字节。串口超时或断开后重新查询结果，避免反复提交。

提交字段按 application/x-www-form-urlencoded 编码，空格用 +，字面加号用 %2B。ssid 为 1 到 32 字节，password 必须出现，开放网络留空，加密网络使用 8 到 63 位可打印 ASCII 或 64 位十六进制。不要把含密码的指令保存在命令历史、截图或日志中。

网页协议沿用相同的路径与表单字段。网页 GET /setup 打开配置页面，连接成功提交后使用 303 跳转 /setup/result，串口直接读取 JSON，不传输网页。OnePrintHP 的网页扫描仅对板子热点开放。OnePrint 由原有配网任务试连并保存。OnePrintHP 沿用原联网失败回退逻辑。
