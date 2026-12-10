# 打印机优先验证清单

来源：`docs/printer-candidates.csv`（Foomatic 快照，按 CMD 分类）。
优先级按“候选数量 × 协议确定性”粗排；数量是数据库记录数，不是销量。

| 优先级 | 品牌 | 候选数 | 带 CMD | 主要驱动 |
|---|---|---|---|---|
| P1 | Ricoh | 720 | 720 | generic-ps(592), generic-pclxl(128) |
| P1 | NRG | 361 | 361 | generic-ps(265), generic-pclxl(96) |
| P1 | Lanier | 351 | 351 | generic-ps(255), generic-pclxl(96) |
| P1 | Savin | 332 | 332 | generic-ps(237), generic-pclxl(95) |
| P1 | Gestetner | 309 | 309 | generic-ps(217), generic-pclxl(92) |
| P1 | Infotec | 226 | 226 | generic-ps(133), generic-pclxl(93) |
| P2 | Samsung | 106 | 106 | generic-pclxl(106) |
| P2 | HP | 105 | 105 | generic-pcl5e(84), hp-zjstream(13) |
| P2 | Xerox | 70 | 70 | generic-pcl5e(69), generic-ps(1) |
| P3 | InfoPrint | 3 | 3 | generic-pclxl(3) |

## 说明

- P1：PostScript/PCLXL 协议明确、数量大，建议优先实机验证（Ricoh/NRG/Lanier/Savin/Gestetner 同源，可先验一台再套用）。
- P2：数量中等或协议较泛，抽验即可。
- P3：长尾，等设备上报后再处理。
- 验证通过后用 `tools/sign_printer_catalog.py` 生成目录并发布。
