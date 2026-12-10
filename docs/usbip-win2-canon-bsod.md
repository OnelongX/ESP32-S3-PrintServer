# Canon MG2580S 经 USB/IP 挂载会导致 Windows 蓝屏（usbip-win2）

## 结论

**不要用 usbip-win2 挂载 Canon MG2580S。** 实测挂载/使用期间 Windows 会
`PAGE_FAULT_IN_NONPAGED_AREA (0x50)` 蓝屏重启。

- Brother MFC-7470D 经 USB/IP 正常（已多次验证）；
- Canon MG2580S 直连 PC 的打印/扫描正常（扫描已验证）；
- 只有 “usbip-win2 UDE + Canon MG2580S” 这一组合会蓝屏。

## 崩溃证据

```
最后一次启动：2026/12/11 1:31:33

BugCheck 0x00000050 (PAGE_FAULT_IN_NONPAGED_AREA)
  1:31:47  C:\Windows\Minidump\121126-14046-01.dmp
  1:30:02  C:\Windows\Minidump\121126-14234-02.dmp
  0:34:24  C:\Windows\Minidump\121126-14234-01.dmp

Kernel-Power 41 / 6008：非正常关机
usbip port：空（挂载未完成即崩溃）
```

三次 `0x50` 的故障地址都落在同一模块偏移（`...c612`），指向 usbip-win2 的
UDE 驱动；Canon 直连时不会出现该蓝屏。

## 处理建议

1. **不要用 USB/IP 挂载 Canon MG2580S**，也不要让托盘自动挂载它；
2. Canon 需要打印/扫描时直连 PC；
3. 托盘已加保护：检测到 Canon MG25xx 时跳过自动挂载；
4. 若要修复该组合，需要向 [usbip-win2](https://github.com/vadimgrn/usbip-win2)
   报告 `0x50` bugcheck，并附上上面的 minidump；
5. 保留 `C:\Windows\Minidump` 下的 dmp 作为证据，直到问题关闭。
