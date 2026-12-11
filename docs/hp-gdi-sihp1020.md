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
- `/etc/sihp1020.dl` 存在且为 **126,151 字节**，SHA256
  `c14fdf0af84d1df40545eef7c7d4e2e07dd58fe933e14cc7c29697209e87cd01`
  （与云端 `/firmware/v1/c14fdf0a….dl` 是同一份）；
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
ls -l /etc/sihp1020.dl     # 126151 字节
```

然后断电重上电打印机（USB 拔掉），观察 `/tmp/printlog`。

## 我们的设备能做什么

- 云端 `dl` 任务（0.3.177+）可以把 `sihp1020.dl` **下载到 ESP32 并校验 SHA-256**
  （公开 URL `/firmware/v1/c14fdf0a….dl` 已验证 200），任务状态回报 `downloaded`；
- 但 ESP32 目前**不会把 `.dl` 通过 USB 发给打印机**（`printer_fw_online` 明确只下载/存储，
  不发送 USB 数据）。如果客户希望由我们的设备完成“下发”，需要新增 sihp 上传流程
  （USB 复位 → 原始 bulk 写入 → 等待重新枚举），属于独立功能。
