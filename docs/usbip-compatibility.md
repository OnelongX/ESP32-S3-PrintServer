# USB/IP 兼容矩阵

判定原则：**设备管理器能枚举，不等于可用**。下表只写实际验证过的结论，
未验证的一律标“未验证”，不推断。

## 打印

| 机型 | 本地 USB | Windows USB/IP 打印 | 结论 |
|---|---|---|---|
| Brother MFC-7470D | ✅ 实测 | ✅ 实测（usbip-win2 + 直连驱动） | 可用；attach/detach 稳定，attach 期间本地打印可完成 |
| Canon MG2580S | ✅ 直连 | ⚠️ **不建议**：ude 驱动可能蓝屏 | 建议直连 PC |
| 其他机型 | 未验证 | 未验证 | 未验证 |

Brother 的 USB/IP 打印在 0.3.154 / 0.3.157 上反复验证：attach `1-1`、
打印测试页、实际出纸。Canon 的蓝屏证据见
`docs/usbip-win2-canon-bsod.md`（`PAGE_FAULT_IN_NONPAGED_AREA 0x50`，
指向 usbip-win2 的 UDE 驱动，三次 minidump）。

### Canon 的处理方式：提醒，不禁止

- 托盘**默认跳过** Canon MG25xx 的自动挂载，并提示“请直连 PC”；
- **不禁止**手动挂载：`usbip.exe attach` 仍可执行，但风险自负；
- 管理台/文档只写“不建议”，不写成“禁止”，也不把它宣传为 USB/IP 兼容。

## 扫描（Windows WIA/TWAIN 经 USB/IP）

| 机型 | 本地网页/手机扫描 | Windows WIA/TWAIN 经 USB/IP |
|---|---|---|
| Brother MFC-7470D | ✅ 实测 | ❌ 未闭环：WIA 能枚举，`Transfer` 失败 |
| Canon MG2580S | ❌ `StartJob`/`read_image` USB 错误 | — |
| 其他 | 未验证 | 未验证 |

WIA/TWAIN 经 USB/IP 失败的原因是厂商 minidriver 拒绝 UDE 虚拟设备，
不是 USB/IP 转发本身；详见 `docs/usbip-wia-limitation.md`。

## 本地扫描

| 机型 | 结果 |
|---|---|
| Brother MFC-7470D | ✅ A4 150/300/600 dpi 完整 JPEG（0.3.169） |
| Canon MG2580S | ❌ `StartJob` 超时 / `read_image` USB 传输错误（与墨水无关） |

## 安全边界

- USB/IP 是 TCP 3240 明文，无通用认证，按部署决定不加 ACL；
- 只在可信局域网使用，不要把 3240 暴露到公网；
- 详见 `docs/usbip-security.md`。


## 2026-12-11 交接实测（Brother MFC-7470D，0.3.159）

- `usbip attach -r 192.168.3.151 -b 1-1` 成功，Windows 枚举出
  `USB\VID_04F9&PID_0271` 复合设备与 `MI_01`（扫描）；
- 设备侧 `usbip=attached`；attach 期间提交本地 RAW 作业，
  4 秒进入 `Printing`、8 秒内完成，**实际出纸已确认**；
- `detach` 后设备回到 `usbip=ready`，再 attach / 再 detach 两轮均稳定，
  无需重启；
- 未覆盖：主机侧经 USB/IP 打印（测试 PC 未绑定厂商 USB 打印驱动）。

详见 `docs/usbip-handback-acceptance.md` 的「本次真机记录」。
## 更新记录

- 2026-12-11：Brother 打印 + 本地扫描验证；Canon USB/IP 蓝屏记录；
  WIA 经 USB/IP 确认不可用；本矩阵随 0.3.157 发布。
- 2026-12-11 续：0.3.159 交接实测（attach/detach 稳定、本地打印出纸）；
  0.3.169 本地扫描 150/300/600 dpi 全部通过。

## USB/IP 开启时本地任务的行为

USB 设备同一时刻只有一个所有者：USB/IP 导出服务。本地 RAW 9100、AirPrint/IPP
和网页扫描都要经过 `usb_job_gate`（最多 3 个等待、90 秒上限）。

| USB/IP 状态 | 本机 AirPrint / RAW 打印 | 本机网页/eSCL 扫描 | PC 经 USB/IP |
|---|---|---|---|
| 关闭（重启后生效） | ✅ 正常 | ✅ 正常 | ❌ 不可用 |
| 开启，未 attach | ✅ 正常 | ✅ 正常 | 可用（attach 后） |
| 开启，attach 但空闲 | ✅ 可穿插（实测 RAW 出纸） | ✅ 可穿插 | 可用 |
| 开启，PC 正在打印/扫描 | ⚠️ 排队，最多 90 秒，可能超时失败 | ⚠️ 同上 | ✅ 占用中 |
| 开启，PC 用 WIA/TWAIN 扫描 | ⚠️ 排队 | ⚠️ 排队 | ❌ 厂商 minidriver 拒绝 UDE |

要点：

- 导出服务**无法判断远端作业的起止**，所以不能在中途把 USB 让给本地任务；
- “独占”是设计行为，不是故障；
- 同时需要手机 AirPrint 和 PC 原厂驱动时，二者只能选其一为主：AirPrint 为主就关闭
  USB/IP；PC 驱动为主就保持开启并接受本地任务排队。

### 关闭开关的坑（≤0.3.173）

运行时关闭 USB/IP 只保存设置并中止当前会话，**不会释放 USB 所有权**；必须重启。
0.3.174 起保存开关后会自动重启，避免“关了开关本地还是打印不了/卡收取数据中”。