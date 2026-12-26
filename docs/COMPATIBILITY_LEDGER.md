# 打印机兼容性剩余台账

> 生成日期：2026-12-22。该台账把目录收录、模拟器画像、协议生成/解码和实体出纸分开记录。

## 汇总

- CUPS/Foomatic/PDF 目录条目：**352**
- 模拟器 YAML 画像文件：**73**（其中 68 个列在正式画像表，5 个是协议族或测试画像）
- brlaser PPD 目录条目：**94**
- Foomatic 目录条目：**154**
- PDF 清单条目：**104**
- 已有 CUPS/brdecode 生成并解码记录：**29 个规范型号名**
- 新增 CUPS 映射尚未做真实打印机出纸验收。

## 状态定义

| 状态 | 含义 |
| --- | --- |
| `brdecode 已记录` | 使用固定 brlaser PPD 生成 Mode-1030 流，并用 `brdecode` 还原测试页。 |
| `brlaser 未逐机解码` | 有 brlaser PPD，并接入 Brother HBP 通用画像，当前没有该型号的独立解码记录。 |
| `目录收录` | 只有 Foomatic/PDF 名称或协议族线索，不能作为可打印承诺。 |
| `实体出纸` | 本台账当前没有把新增映射标成实体出纸通过。 |

## 已有 brdecode 记录

| 型号 | 目录来源 | 模拟器/OnePrint | 实体出纸 |
| --- | --- | --- | --- |
| Brother DCP-1510 series | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother DCP-7030 | foomatic_catalog | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother DCP-7040 | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother DCP-7055 | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother DCP-7060D | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother DCP-7065DN | foomatic_catalog | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother DCP-7080 | pdf_catalog | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother DCP-B7500D series | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother DCP-L2520D series | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother DCP-L2540DW series | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother FAX-2820 | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother HL-1110 series | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother HL-1200 series | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother HL-2130 | foomatic_catalog | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother HL-2130 series | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother HL-2140 | foomatic_catalog | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother HL-2140 series | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother HL-2220 series | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother HL-2240 | foomatic_catalog | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother HL-2240 series | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother HL-2250DN series | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother HL-2260 | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother HL-2270DW series | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother HL-L2300D series | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother HL-L2320D series | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother MFC-1810 series | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother MFC-7320 | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother MFC-7340 | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother MFC-7360N | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother MFC-7420 | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother MFC-7460DN | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |
| Brother MFC-L2710DW series | brlaser_ppd | brother_brlaser_cups.yaml；OnePrint 已有匹配 | 未验收 |

## 剩余记录

下面列出不在上述 `brdecode` 型号名集合中的全部目录行。`brlaser 未逐机解码` 仍然可以复用通用画像，但还不能写成该型号已经通过。

### brlaser PPD，尚未逐机解码（68 条）

| 品牌 | 型号 | 协议线索 | 模拟器状态 | OnePrint/实体状态 |
| --- | --- | --- | --- | --- |
| Brother | DCP-1600 series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | DCP-1610W series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | DCP-7055W | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | DCP-7070DW | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | DCP-8065DN | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | DCP-L2500D series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | DCP-L2510D series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | DCP-L2520DW series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | DCP-L2530DW series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | DCP-L2537DW | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | DCP-L2550DW series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | DCP-L2560DW series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | DocuPrint P265 dw | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | FAX-2840 | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-1210W series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-1430 series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-2030 series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-2150N | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-2230 series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-2240D series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-2260D | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-2280DW | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-5030 series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-5040 series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-5140 series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-5250DN series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-5350DN series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-5370DW series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-5450DN series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L1232W | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2305 series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2310D series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2325DW | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2335D series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2340D series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2350DW series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2360D series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2370DN series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2375DW series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2380DW series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2390DW | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2400D | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2400DW | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2400DWE | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2402D | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2405W | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2440DW | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2460DW | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L2480DW | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | HL-L5000D series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | LJ2650DN | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | MFC-1910W series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | MFC-7240 | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | MFC-7365DN | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | MFC-7440N | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | MFC-7860DW | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | MFC-8710DW | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | MFC-8860DN | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | MFC-9160 | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | MFC-L2685DW | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | MFC-L2690DW | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | MFC-L2700DN series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | MFC-L2700DW series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | MFC-L2710DN series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | MFC-L2740DW series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | MFC-L2750DW series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | MFC-L2800DW | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |
| Brother | MFC-L5800DW series | brother_hbp | Brother HBP 通用画像（brother_brlaser_cups.yaml） | 匹配逻辑已覆盖；未逐机解码，未实体验收 |

### Foomatic/CUPS 目录收录（149 条）

| 品牌 | 型号 | 协议线索 | 模拟器状态 | OnePrint/实体状态 |
| --- | --- | --- | --- | --- |
| Brother | 4550 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | DCP-1200 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | DCP-7010 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | DCP-7020 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | DCP-7025 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | DCP-7045N | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | DCP-8020 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | DCP-8025D | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | DCP-8040 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | DCP-8045D | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | DCP-8080DN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | DCP-8085DN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | DCP-9010CN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | DCP-9040CN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | DCP-9045CDN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HJ-400 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1020 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1030 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1040 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1050 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1060 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1070 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-10h | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-10V | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1230 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1240 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1250 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1260 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1270N | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1430 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1435 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1440 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1450 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1470N | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1650 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1650/70N | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1660e | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1670N | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1850 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1850/70N | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-1870N | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-2030 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-2035 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-2040 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-2060 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-2070N | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-2135 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-2142 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-2170W | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-2400CeN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-2460 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-2460N | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-2600CN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-2700CN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-3070CW | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-3260N | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-3400CN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-3450CN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-4000CN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-4040CN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-4050CDN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-4070CDW | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-4Ve | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-5030 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-5040 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-5050 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-5070N | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-5140 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-5150D | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-5170DN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-5240 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-5250DN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-5270DN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-5350DN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-5370DW | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-5380DN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-6050 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-6050D/DN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-630 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-660 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-7050 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-7050N | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-720 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-730 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-760 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-8 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-8050N | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-820 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-960 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MC-3000 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC 7150C | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-295CN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-4350 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-6550MC | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-7225N | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-7450 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-7820N | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-7840N | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-7840W | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-8220 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-8300 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-8370DN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-8380DN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-8420 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-8440 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-8480DN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-8600 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-8640D | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-8670DN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-8680DN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-8820D | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-8840D | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-8880DN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-8890DW | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-9010CN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-9050 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-9100c | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-9120CN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-9320CW | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-9420CN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-9440CN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-9450CDN | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-9500 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-9600 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-P2500 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC9840CDW | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MP-21C | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-1500PC | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-18R | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-1950 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-1950VP | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-1960 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-2300 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-2420PC | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-2450DX | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-2500PC | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-2600 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-2610 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-3600 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-550A | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-9200DX | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-9200PC | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-9400 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-9500PC | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-9600 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | PT-PC | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | QL-500 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | QL-550 | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | QL-650TD | foomatic_reference | 目录条目 | 未做型号级协议验收，未实体验收 |

### PDF 清单收录（103 条）

| 品牌 | 型号 | 协议线索 | 模拟器状态 | OnePrint/实体状态 |
| --- | --- | --- | --- | --- |
| Brother | DCP-7080D | brother_hbp | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | DCP-7180DN | brother_hbp | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | HL-2240D | brother_hbp | 目录条目 | 未做型号级协议验收，未实体验收 |
| Brother | MFC-7360 | brother_hbp | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | E3100 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | E460 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | E470 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | iP2700 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | iP2800 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | LBP2900 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | LBP2900+ | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | LBP2900B | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | LBP3000 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | MG2400 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | MG2500 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | MG2900 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | MG3000 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | MP230 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | MP250 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | MP270 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | MP280 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | MP490 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | MP493 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | MP495 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | MX340 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | MX350 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | MX360 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | MX410 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | MX420 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | P200 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Canon | TS3100 | canon_bjl_or_capt | 目录条目 | 未做型号级协议验收，未实体验收 |
| Dell | B1163 | catalog | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L1110 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L1118 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L1119 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L310 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L3110 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L3118 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L313 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L3150 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L3151 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L3153 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L3250 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L3251 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L3253 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L3255 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L4168 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L4260 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L4266 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| Epson | L4268 | epson_escpr | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | CP1025 | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | Laser 103a | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | Laser 107a | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | Laser 108a | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | Laser MFP 131a | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | Laser MFP 133a | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | Laser MFP 135a | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | Laser MFP 136a | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | Laser MFP 138a | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | LaserJet 1018 | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | LaserJet 1020 | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | LaserJet 1020 Plus | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | LaserJet 1022 | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | LaserJet 1022n | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | LaserJet 1022nw | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | LaserJet Pro MFP M125a | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | LaserJet Pro MFP M125nw | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | LaserJet Pro MFP M126a | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | LaserJet Pro MFP M126fn | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | LaserJet Pro MFP M126nw | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | LaserJet Pro MFP M128a | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | LaserJet Pro MFP M128fn | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | LaserJet Pro MFP M128fp | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | M1005 | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | M1120 | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | M1132 | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | M1136 | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | M1319f | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | P1005 | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | P1006 | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | P1007 | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | P1008 | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | P1102 | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | P1106 | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | P1108 | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | P1505 | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| HP | P2035 | hp_host_based | 目录条目 | 未做型号级协议验收，未实体验收 |
| Samsung | M2070 | samsung_qpdl | 目录条目 | 未做型号级协议验收，未实体验收 |
| Samsung | M2070FW | samsung_qpdl | 目录条目 | 未做型号级协议验收，未实体验收 |
| Samsung | M2070W | samsung_qpdl | 目录条目 | 未做型号级协议验收，未实体验收 |
| Samsung | M2071 | samsung_qpdl | 目录条目 | 未做型号级协议验收，未实体验收 |
| Samsung | ML-1910 | samsung_qpdl | 目录条目 | 未做型号级协议验收，未实体验收 |
| Samsung | ML-1915 | samsung_qpdl | 目录条目 | 未做型号级协议验收，未实体验收 |
| Samsung | ML-2160 | samsung_qpdl | 目录条目 | 未做型号级协议验收，未实体验收 |
| Samsung | ML-2161 | samsung_qpdl | 目录条目 | 未做型号级协议验收，未实体验收 |
| Samsung | ML-2162 | samsung_qpdl | 目录条目 | 未做型号级协议验收，未实体验收 |
| Samsung | ML-2165 | samsung_qpdl | 目录条目 | 未做型号级协议验收，未实体验收 |
| Samsung | ML-2168 | samsung_qpdl | 目录条目 | 未做型号级协议验收，未实体验收 |
| Samsung | ML-2525 | samsung_qpdl | 目录条目 | 未做型号级协议验收，未实体验收 |
| Samsung | SCX-3400 | samsung_qpdl | 目录条目 | 未做型号级协议验收，未实体验收 |
| Samsung | SCX-3401 | samsung_qpdl | 目录条目 | 未做型号级协议验收，未实体验收 |
| Samsung | SCX-3405 | samsung_qpdl | 目录条目 | 未做型号级协议验收，未实体验收 |
| Samsung | SCX-3406 | samsung_qpdl | 目录条目 | 未做型号级协议验收，未实体验收 |

## 需要保留的边界记录

| 项目 | 当前记录 | 下一步证据 |
| --- | --- | --- |
| HP LaserJet 1020 | `03f0:2b17`、ZjStream画像已存在。冷启动固件上传目前只完成首个16KB块，设备未返回 `FWVER`，因此没有完成端到端打印。 | 需要HP1020一次正常冷启动上传抓包，确认首块之后的握手。 |
| Brother DCP-7380 | 现有 `brother_dcp7380_mode1030.yaml` 使用 `04f9:0330`，而 USB IDs 将该 PID 标为 HL-L2380DW。`04f9:036b` 标为 MFC-7380。当前没有可信的 DCP-7380 Linux PPD/USB身份，不能把该画像算作已兼容。 | 需要 DCP-7380 实机 `lsusb -v` 与 Linux PPD 或 USB 抓包。 |
| 通用协议族画像 | `0000:0000` 仅是测试占位身份，不能用于真实 USB 自动识别。 | 需要每个真实型号的 VID:PID、IEEE1284 字符串和协议样本。 |
| 新增 Brother brlaser 映射 | 已完成 CUPS 生成与 `brdecode` 记录的型号已单列。 | 逐型号接入模拟器并用同一校准页做实体出纸验收。 |

## 证据来源

- 固定 brlaser 源：`edf2770c4573973d5b90ce57ec407e675348c196`。
- 目录文件：`profiles/cups_catalog.json`。
- 模拟器画像目录：`profiles/*.yaml`。
- PDF 清单：`PrintBridge-V4.0.1-支持机型一览(1).pdf`。
- USB ID 参考：`https://raw.githubusercontent.com/vcrhonek/hwdata/master/usb.ids`。

## 结论

当前已经把能查到的名称和协议线索全部保存到目录，并把剩余条目逐条列出。剩余条目需要协议样本、型号级解码记录或实体出纸证据后，才能升级为“已兼容”。
