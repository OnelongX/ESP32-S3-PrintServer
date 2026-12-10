# 打印机兼容性扩展：Foomatic 分类结果

## 数据来源

- OpenPrinting `foomatic-db` master 快照，2026-12-11 拉取；
- 压缩包 SHA256：`b1797c77c059c3099730afcf0b8266d7916038d7f46ddde070dca12e33b92a9c`；
- 只取 `db/source/printer/*.xml`，共 **6,023** 个文件，全部可解析；
- 完整结果：`docs/printer-candidates.csv`（make/model/MFG/MDL/CMD/建议驱动/置信度）。

## 分类结果

| 项 | 数量 |
|---|---|
| 解析文件 | 6,023 |
| 带 MFG 字段 | 4,104 |
| 带 CMD 字段 | 3,185 |
| 可按已有协议编码（候选） | **2,589** |

按驱动分布：

| 驱动 | 数量 |
|---|---|
| `generic-ps`（PostScript） | 1,701 |
| `generic-pclxl`（PCL XL / PCL 6） | 721 |
| `generic-pcl5e`（PCL 5） | 154 |
| `hp-zjstream`（HP ACL） | 13 |

品牌前几名：Ricoh 720、NRG 361、Lanier 351、Savin 332、Gestetner 309、
Infotec 226、Samsung 106、HP 105、Xerox 70。

## 关键结论

1. **Foomatic 不提供 USB VID:PID**，只有 IEEE-1284 的 MFG/MDL/CMD；
   `autodetect/usb/id` 在这批文件里为空，因此**不能**从它直接生成
   `OPC1` 目录（目录按 VID:PID 或 MDL 匹配）。
2. 这 2,589 个机型说明“协议层面有戏”，不等于硬件可用；
   仍需实机打印验证。
3. 真正的“按身份收机型”应来自设备上报：云端 `cups_candidate` 表已在收集
   未匹配设备的 VID:PID/MFG/MDL/CMD，运营实测后写进目录即可。

## 下一步

1. 用 `tools/classify_printer_db.py <目录> <输出.csv>` 可重跑分类；
2. 对高价值品牌（Ricoh/NRG/Lanier/Savin/Gestetner/Infotec 等 PostScript 系）
   优先安排实机验证；
3. 验证通过后，用 `tools/sign_printer_catalog.py` 生成 `OPC1` 目录并发布；
4. 目录只补“固件没匹配到”的机型，不覆盖已正确匹配的驱动。

## 复现

```bash
curl -L --proxy http://127.0.0.1:7897 \
  https://codeload.github.com/OpenPrinting/foomatic-db/tar.gz/refs/heads/master \
  -o foomatic-db.tar.gz
tar -xzf foomatic-db.tar.gz 'foomatic-db-master/db/source/printer'
python3 tools/classify_printer_db.py foomatic-db-master/db/source/printer docs/printer-candidates.csv
```
