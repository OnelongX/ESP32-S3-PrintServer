# 客户反馈：sihp1020.dl 下发不了（2026-12-11）

## 客户给的是什么

`30-printcheck.zip` 是客户 **Linux 打印盒**（MIPS/OpenWrt 类）的 udev 热插拔包：

- `30-printcheck`：USB `add` 事件里按 VID:PID 找 `sihp*.dl`，然后
  `cat $FIRMWARE > /dev/usb/lpN` 把 HP GDI 固件“下发”给打印机；
- `usb_printerid`：MIPS 二进制，仅用于日志；
- `说明.txt`：固件放 `/etc/`，脚本放 `/etc/hotplug.d/usb/`。

这台打印盒不是我们的设备，脚本是客户自己/第三方维护的。

## 脚本本身的问题（已确认）

原版第 76–87 行：

```sh
for i in $(seq 10); do
    ...
    if [ -c $DEVICE ]; then
        if cat $FIRMWARE > $DEVICE ; then
            echo "... download successful."
        else
            echo "... download failed."
        fi
    exit                # ← 在 if 内、cat 外
    fi
    sleep 1
done
```

1. **重试循环无效**：第一次迭代只要设备节点存在，`cat` 之后立即 `exit`，10 次重试从未发生；
2. 失败后没有记录设备节点/固件大小/重新枚举结果，无法定位；
3. `p910nd` 可能先占用 `/dev/usb/lpN`，脚本没有先停后起。

## HP GDI（sihp1020）下发的必要条件

- 打印机必须是**刚上电的 GDI 模式**（USB 先拔掉，断电重上电，再插 USB，让热插拔事件在打印守护占用之前触发）；
- USB 直连，不要经过 HUB；
- `/dev/usb/lp0` 存在（`usblp` 已加载）；
- `/etc/sihp1020.dl` 存在且为 **128,999 字节**，SHA256
  `9a6d03c858d9cf64ba86fdbe6cf0beec1297d2e45e606162b19f3857efae4ff4`
  （与云端 `/firmware/v1/9a6d03c8….dl` 是同一份），且必须是 **ACL/PJL** 封装
  （开头 `1b 25 2d 31 32 33 34 35 58` = `ESC %-12345X@PJL ENTER LANGUAGE=ACL`）；
  加载成功后设备 ID 必须是 `FWVER:20080222`。
  **旧文件（126,151 字节 / md5 `86403c3b…` / `FWVER:20041129`）会被打印机接受并回显版本号，
  但成像失败、只出白纸**——2026-12-24 之前 OnePrint 准入的正是这一份；
- 上传成功后打印机会**重新枚举**（PID 变化），`/tmp/printlog` 里能看到新的 `PRODUCT=`。

## 给客户的修正版

`tools/hp-gdi-30-printcheck`：

- 修掉 `exit` 位置，改为最多 10 次、成功即停；
- 记录固件大小、每次尝试结果、上传后重新枚举的 `PRODUCT`；
- 预置 HP GDI 型号映射（2b17=1020、4117=1018、1317=1005 等）；
- 兼容 busybox/ash。

部署：

```sh
cp hp-gdi-30-printcheck /etc/hotplug.d/usb/30-printcheck
chmod 755 /etc/hotplug.d/usb/30-printcheck
ls -l /etc/sihp1020.dl     # 128999 字节
```

然后断电重上电打印机（USB 拔掉），观察 `/tmp/printlog`。

## 我们的设备能做什么

- 设备端已能完成完整流程：按精确型号缓存固件、校验长度与 SHA-256、冷启动时通过 USB
  下发、读取 IEEE 1284 设备 ID 确认（`src/printer_fw_store.c`）。在线获取接口已停用
  （旧接口返回 HTTP 410），当前只接受用户上传并自动下发本地缓存。
- 2026-12-24 起新增三道门禁：下发前校验载荷必须是 ACL/PJL 封装；1020 的就绪判据从
  “有 `FWVER` 即可”收紧为“必须是 `FWVER:20080222`”；版本不符时不放行打印，也不在
  打印机运行中自动重发——需要给打印机断电重上电才会重新下发。
- 之前“ESP32 不会把 `.dl` 通过 USB 发给打印机”的说法已过期作废。
