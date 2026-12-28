# 兼容性列表

> 版本：2026-12-22。此文件是便于 AI 和测试人员快速阅读的摘要，逐条记录请看同目录的 `COMPATIBILITY_LEDGER.md`。

## 状态总览

| 类别 | 数量 | 当前含义 |
| --- | ---: | --- |
| 模拟器正式画像表 | 68 | 有独立 YAML 画像和参考 VID:PID，但仍需按型号做闭环验收 |
| CUPS/brlaser 目录 | 94 | 有 PPD 或 brlaser 资料，未全部逐机解码 |
| Foomatic 目录 | 154 | 目录资料，不能直接当成模拟器支持 |
| PDF 清单 | 104 | PDF 中出现的型号，未全部建立真实协议画像 |
| CUPS/brdecode 记录 | 29 | 已有生成流并解码到测试页的 Brother 规范型号名 |

## 已有 CUPS/brdecode 记录

| 品牌 | 型号 | 记录状态 |
| --- | --- | --- |
| Brother | DCP-1510 | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | DCP-7030 | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | DCP-7040 | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | DCP-7055 | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | DCP-7060D | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | DCP-7065DN | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | DCP-7080 | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | DCP-B7500D | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | DCP-L2520D | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | DCP-L2540DW | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | FAX-2820 | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | HL-1110 | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | HL-1200 | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | HL-2130 | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | HL-2140 | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | HL-2220 | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | HL-2240 | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | HL-2250DN | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | HL-2260 | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | HL-2270DW | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | HL-L2300D | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | HL-L2320D | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | MFC-1810 | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | MFC-7320 | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | MFC-7340 | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | MFC-7360N | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | MFC-7420 | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | MFC-7460DN | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |
| Brother | MFC-L2710DW | 已生成 Mode-1030 流并用 brdecode 还原测试页；实体出纸仍待验收 |

## 模拟器正式画像表（68 个）

| 画像文件 | VID:PID | 型号 | 协议人格 |
| --- | --- | --- | --- |
| `brother_dcp7060d_gen1.yaml` | `04f9:0248` | Brother DCP-7060D (Gen1 Duplex HBP + Vendor Scan) | `brother_gen1_packbits` |
| `brother_dcp7065dn_gen1.yaml` | `04f9:024a` | Brother DCP-7065DN (Gen1 Duplex + ADF Vendor Scan) | `brother_gen1_packbits` |
| `brother_dcp7080_mode1030.yaml` | `04f9:0330` | Brother DCP-7080 (Gen2 Mode-1030 JBIG1 + Scan) | `brother_mode1030` |
| `brother_dcpl2540dw_mode1030.yaml` | `04f9:032b` | Brother DCP-L2540DW (Mode-1030 + IPP-USB + ADF) | `brother_mode1030` |
| `brother_dcpl2548dw_mode1030.yaml` | `04f9:0566` | Brother DCP-L2548DW (Gen2 Mode-1030 JBIG1 + IPP-USB/AirPrint + eSCL ADF) | `brother_mode1030` |
| `brother_dcpt420w_ippusb.yaml` | `04f9:046e` | Brother DCP-T420W (Color Ink Tank + IPP-USB + Scan) | `airprint_ippusb` |
| `brother_hl1218w_gen1.yaml` | `04f9:006a` | Brother HL-1218W (Gen1 Compact Laser HBP) | `brother_gen1_packbits` |
| `brother_hl2130_gen1.yaml` | `04f9:0039` | Brother HL-2130 (Gen1 PackBits/DeltaRow HBP) | `brother_gen1_packbits` |
| `brother_hl2240_gen1.yaml` | `04f9:0045` | Brother HL-2240 (Gen1 PackBits/DeltaRow HBP) | `brother_gen1_packbits` |
| `brother_mfc7360_gen1.yaml` | `04f9:024d` | Brother MFC-7360 (Gen1 PackBits/DeltaRow HBP + Vendor Scanner) | `brother_gen1_packbits` |
| `brother_mfcl2710dw_mode1030.yaml` | `04f9:03e2` | Brother MFC-L2710DW (Mode-1030 + IPP-USB + 50-Sheet ADF) | `brother_mode1030` |
| `canon_lbp2900_capt2.yaml` | `04a9:2676` | Canon LASER SHOT LBP2900 (CAPT 2.0 Ping-Pong + 32KB FIFO) | `canon_capt` |
| `canon_lbp3000_capt2.yaml` | `04a9:266a` | Canon LBP3000 (CAPT 2.0 Ping-Pong + 32KB FIFO) | `canon_capt` |
| `canon_lbp3010_capt3.yaml` | `04a9:26da` | Canon LBP3010/LBP3018 (CAPT 3.0) | `canon_capt` |
| `canon_lbp6018_capt3.yaml` | `04a9:271a` | Canon LBP6018 (CAPT 3.0 Sequence-Numbered Handshake + Hi-SCoA) | `canon_capt` |
| `canon_lbp6030_ufr2.yaml` | `04a9:279a` | Canon imageCLASS LBP6030 (UFR II / AirPrint IPP-USB) | `airprint_ippusb` |
| `canon_lbp6230dn_ufr2.yaml` | `04a9:2772` | Canon imageCLASS LBP6230dn (UFR II / Duplex Laser) | `airprint_ippusb` |
| `canon_lbp810_capt1.yaml` | `04a9:260a` | Canon LBP-810 (CAPT 1.0 Legacy Ping-Pong) | `canon_capt` |
| `canon_mf113w_mfp.yaml` | `04a9:2805` | Canon imageCLASS MF113w (Compact Laser MFP + IPP-USB) | `airprint_ippusb` |
| `canon_mf244dw_mfp.yaml` | `04a9:27d1` | Canon imageCLASS MF244dw (Duplex Laser + ADF + IPP-USB) | `airprint_ippusb` |
| `canon_mf3010_mfp.yaml` | `04a9:2759` | Canon i-SENSYS MF3010 (CAPT/UFRII + Vendor Scan) | `canon_capt` |
| `canon_mf4750_mfp.yaml` | `04a9:2774` | Canon imageCLASS MF4750 (IPP-USB MFP + ADF) | `airprint_ippusb` |
| `canon_pixma_g1810.yaml` | `04a9:183e` | Canon PIXMA G1810 (Single-Function Ink Tank) | `airprint_ippusb` |
| `canon_pixma_g2810.yaml` | `04a9:183a` | Canon PIXMA G2810（USB 上报 `G2010 series`） | `canon-g2810-bjr` · Lite 本地打印已验证，扫描待验证 |
| `canon_pixma_g3800.yaml` | `04a9:1794` | Canon PIXMA G3800 (Inkjet Tank + IPP-USB + Scan) | `airprint_ippusb` |
| `canon_pixma_g3810.yaml` | `04a9:1840` | Canon PIXMA G3810 (Ink Tank MFP + AirPrint IPP-USB + Scan) | `airprint_ippusb` |
| `canon_pixma_g3820.yaml` | `04a9:18b5` | Canon PIXMA G3820 (Ink Tank MFP + AirPrint IPP-USB + Scan) | `airprint_ippusb` |
| `canon_pixma_ip2780.yaml` | `04a9:10d3` | Canon PIXMA iP2780 (Classic Home Color Inkjet) | `airprint_ippusb` |
| `canon_pixma_ts3380.yaml` | `04a9:185b` | Canon PIXMA TS3380 (AirPrint IPP-USB Color Inkjet) | `airprint_ippusb` |
| `canon_pixma_ts3480.yaml` | `04a9:18ba` | Canon PIXMA TS3480 (AirPrint Color Inkjet MFP) | `airprint_ippusb` |
| `canon_pixma_ts5380.yaml` | `04a9:1886` | Canon PIXMA TS5380 (Duplex AirPrint Color Inkjet MFP) | `airprint_ippusb` |
| `epson_l3110_mfp.yaml` | `04b8:1142` | Epson EcoTank L3110 (Color Ink Tank + Vendor Scan) | `airprint_ippusb` |
| `epson_l3150_mfp.yaml` | `04b8:1143` | Epson EcoTank L3150 (AirPrint IPP-USB + Scan) | `airprint_ippusb` |
| `epson_l3250_mfp.yaml` | `04b8:118a` | Epson EcoTank L3250 (AirPrint IPP-USB + Scan) | `airprint_ippusb` |
| `epson_l4168_mfp.yaml` | `04b8:1135` | Epson L4168 (Duplex Color Ink Tank + AirPrint IPP-USB) | `airprint_ippusb` |
| `epson_l4268_mfp.yaml` | `04b8:118e` | Epson L4268 (Duplex Color Ink Tank + AirPrint IPP-USB) | `airprint_ippusb` |
| `epson_m1128_mono.yaml` | `04b8:1158` | Epson WorkForce M1128 (Mono Ink Tank + AirPrint IPP-USB) | `airprint_ippusb` |
| `fujixerox_cp115w_color.yaml` | `0924:42ad` | Fuji Xerox DocuPrint CP115w (Color Laser + IPP-USB) | `airprint_ippusb` |
| `fujixerox_m115b_gen1.yaml` | `0924:429e` | Fuji Xerox DocuPrint M115b MFP (HBP + Vendor Scan) | `brother_gen1_packbits` |
| `fujixerox_m225z_mfp.yaml` | `0924:42b5` | Fuji Xerox DocuPrint M225z MFP (Mode-1030 + IPP-USB + ADF) | `brother_mode1030` |
| `fujixerox_p115b_gen1.yaml` | `0924:429a` | Fuji Xerox DocuPrint P115b (HBPL / HBP) | `brother_gen1_packbits` |
| `fujixerox_p225db_mode1030.yaml` | `0924:42b2` | Fuji Xerox DocuPrint P225db (Duplex Mode-1030 JBIG1) | `brother_mode1030` |
| `generic_airprint_ippusb.yaml` | `1209:9104` | Modern AirPrint + IPP-USB + eSCL Chunked ADF Multifunction Simulator | `airprint_ippusb` |
| `hp_laser_107w_qpdl_v3.yaml` | `03f0:8c4a` | HP Laser 107w (SPL / QPDL v3 + IPP-USB) | `spl_qpdl` |
| `hp_laser_mfp_136w.yaml` | `03f0:f32a` | HP Laser MFP 136w (SPL / QPDL v3 + IPP-USB + Scan) | `spl_qpdl` |
| `hp_laserjet_1005_zjs.yaml` | `03f0:1317` | HP LaserJet 1005 (GDI ZjStream + .dl Firmware) | `gdi_zjs_firmware` |
| `hp_laserjet_1018_zjs.yaml` | `03f0:4117` | HP LaserJet 1018 (GDI ZjStream + .dl Firmware) | `gdi_zjs_firmware` |
| `hp_laserjet_1020_zjs.yaml` | `03f0:2b17` | HP LaserJet 1020 (GDI ZjStream + Two-Stage .dl Firmware Hotload) | `gdi_zjs_firmware` |
| `hp_laserjet_m1213nf_mfp.yaml` | `03f0:052a` | HP LaserJet Pro M1213nf MFP (GDI ZJS + Vendor Scan) | `gdi_zjs_firmware` |
| `hp_laserjet_m126a_mfp.yaml` | `03f0:222a` | HP LaserJet Pro MFP M126a (AirPrint IPP-USB + Scan) | `airprint_ippusb` |
| `hp_laserjet_m15w.yaml` | `03f0:8f2a` | HP LaserJet Pro M15w (AirPrint IPP-USB) | `airprint_ippusb` |
| `hp_laserjet_p1007_xqx.yaml` | `03f0:4817` | HP LaserJet P1007 (GDI XQX/ZJS + .dl Firmware) | `gdi_zjs_firmware` |
| `hp_laserjet_p1008_xqx.yaml` | `03f0:4917` | HP LaserJet P1008 (GDI XQX/ZJS + .dl Firmware) | `gdi_zjs_firmware` |
| `hp_laserjet_p1106_zjs.yaml` | `03f0:012a` | HP LaserJet Pro P1106 (GDI ZjStream) | `gdi_zjs_firmware` |
| `hp_laserjet_p1108_zjs.yaml` | `03f0:022a` | HP LaserJet Pro P1108 (GDI ZjStream) | `gdi_zjs_firmware` |
| `lenovo_lj2200_gen1.yaml` | `17ef:5522` | Lenovo LJ2200 (Brother-OEM Gen1 HBP PackBits) | `brother_gen1_packbits` |
| `lenovo_lj2205_gen1.yaml` | `17ef:5525` | Lenovo LJ2205 (Brother-OEM Gen1 HBP PackBits) | `brother_gen1_packbits` |
| `lenovo_lj2400_gen1.yaml` | `17ef:5524` | Lenovo LJ2400 (Brother-OEM Gen1 HBP PackBits) | `brother_gen1_packbits` |
| `lenovo_lj2605d_mode1030.yaml` | `17ef:5605` | Lenovo LJ2605D (Duplex Mode-1030 JBIG1) | `brother_mode1030` |
| `lenovo_m7400_gen1.yaml` | `17ef:5740` | Lenovo M7400 MFP (Gen1 HBP + Vendor Scan) | `brother_gen1_packbits` |
| `lenovo_m7605d_mode1030.yaml` | `17ef:5765` | Lenovo M7605D MFP (Duplex Mode-1030 + Vendor Scan) | `brother_mode1030` |
| `samsung_m2020_qpdl_v2.yaml` | `04e8:3321` | Samsung Xpress M2020 (SPL / QPDL v2) | `spl_qpdl` |
| `samsung_m2070_qpdl_v2.yaml` | `04e8:3469` | Samsung Xpress M2070 (SPL / QPDL v2) | `spl_qpdl` |
| `samsung_ml1640_qpdl_v1.yaml` | `04e8:3292` | Samsung ML-1640 (SPL / QPDL v1) | `spl_qpdl` |
| `samsung_ml1660_qpdl_v2.yaml` | `04e8:3301` | Samsung ML-1660 (SPL / QPDL v2) | `spl_qpdl` |
| `samsung_ml2165_qpdl_v2.yaml` | `04e8:330f` | Samsung ML-2165 (SPL / QPDL v2) | `spl_qpdl` |
| `samsung_scx3200_qpdl_v2.yaml` | `04e8:3441` | Samsung SCX-3200 MFP (SPL / QPDL v2 + Vendor Scan) | `spl_qpdl` |
| `samsung_scx3405_qpdl_v2.yaml` | `04e8:344f` | Samsung SCX-3405 MFP (SPL / QPDL v2 + Vendor Scan) | `spl_qpdl` |

## 未升级为“已兼容”的记录

- 其余 brlaser PPD 行可以复用 Brother HBP 通用画像，但没有该型号独立 `brdecode` 记录。
- Foomatic/PDF 目录行只保留名称和协议线索，不能作为真实 USB 兼容承诺。
- 新增映射尚未统一完成真实打印盒子出纸验收。
- HP LaserJet 1020 的冷启动固件握手未完成。
- Brother DCP-7380 的当前研究画像 PID 与 USB ID 资料冲突，暂不自动映射。
- `0000:0000` 是协议族测试占位身份，不代表真实 USB 型号。

## 完整台账

完整的 352 条逐行记录见 [`COMPATIBILITY_LEDGER.md`](COMPATIBILITY_LEDGER.md)。台账字段包括来源、协议线索、模拟器覆盖、OnePrint 状态、实体出纸状态和下一步证据。
