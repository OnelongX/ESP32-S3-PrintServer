# -*- coding: utf-8 -*-
"""Build the OnePrint 0.3.155 flashing tutorial as a Word document."""
import os
import sys

from docx import Document
from docx.enum.section import WD_SECTION
from docx.enum.table import WD_TABLE_ALIGNMENT
from docx.enum.text import WD_ALIGN_PARAGRAPH
from docx.oxml import OxmlElement
from docx.oxml.ns import qn
from docx.shared import Cm, Pt, RGBColor

OUT = sys.argv[1] if len(sys.argv) > 1 else "OnePrint-0.3.155-刷机教程.docx"

CN = "微软雅黑"
LATIN = "Calibri"
CODE_FONT = "Consolas"
BLUE = RGBColor(0x1F, 0x4E, 0x79)
DARK = RGBColor(0x26, 0x26, 0x26)
GREY = RGBColor(0x59, 0x59, 0x59)


def east_asia(run, name):
    rpr = run._element.get_or_add_rPr()
    rfonts = rpr.find(qn("w:rFonts"))
    if rfonts is None:
        rfonts = OxmlElement("w:rFonts")
        rpr.append(rfonts)
    rfonts.set(qn("w:eastAsia"), name)


def set_run(run, size=10.5, bold=False, color=DARK, font=LATIN, ea=CN, italic=False):
    run.font.name = font
    run.font.size = Pt(size)
    run.font.bold = bold
    run.font.italic = italic
    run.font.color.rgb = color
    east_asia(run, ea)


def shade_paragraph(p, fill):
    ppr = p._p.get_or_add_pPr()
    shd = OxmlElement("w:shd")
    shd.set(qn("w:val"), "clear")
    shd.set(qn("w:color"), "auto")
    shd.set(qn("w:fill"), fill)
    ppr.append(shd)


def shade_cell(cell, fill):
    tcpr = cell._tc.get_or_add_tcPr()
    shd = OxmlElement("w:shd")
    shd.set(qn("w:val"), "clear")
    shd.set(qn("w:color"), "auto")
    shd.set(qn("w:fill"), fill)
    tcpr.append(shd)


def body(text, space_after=4, size=10.5, bold=False, color=DARK):
    p = doc.add_paragraph()
    p.paragraph_format.space_after = Pt(space_after)
    p.paragraph_format.line_spacing = 1.25
    r = p.add_run(text)
    set_run(r, size=size, bold=bold, color=color)
    return p


def bullet(text):
    p = doc.add_paragraph(style="List Bullet")
    p.paragraph_format.space_after = Pt(2)
    p.paragraph_format.line_spacing = 1.2
    r = p.add_run(text)
    set_run(r, size=10.5)
    return p


def h1(text):
    p = doc.add_heading(level=1)
    p.paragraph_format.space_before = Pt(14)
    p.paragraph_format.space_after = Pt(6)
    r = p.add_run(text)
    set_run(r, size=16, bold=True, color=BLUE)
    return p


def h2(text):
    p = doc.add_heading(level=2)
    p.paragraph_format.space_before = Pt(10)
    p.paragraph_format.space_after = Pt(4)
    r = p.add_run(text)
    set_run(r, size=12.5, bold=True, color=BLUE)
    return p


def code(text):
    p = doc.add_paragraph()
    p.paragraph_format.space_before = Pt(2)
    p.paragraph_format.space_after = Pt(6)
    p.paragraph_format.left_indent = Cm(0.3)
    p.paragraph_format.line_spacing = 1.15
    shade_paragraph(p, "F2F2F2")
    lines = text.split("\n")
    for i, line in enumerate(lines):
        if i:
            p.add_run().add_break()
        r = p.add_run(line if line else " ")
        set_run(r, size=9, font=CODE_FONT, ea=CODE_FONT, color=RGBColor(0x1A, 0x1A, 0x1A))
    return p


def note(text, fill="FFF2CC", color=RGBColor(0x7F, 0x60, 0x00)):
    p = doc.add_paragraph()
    p.paragraph_format.space_before = Pt(4)
    p.paragraph_format.space_after = Pt(6)
    p.paragraph_format.left_indent = Cm(0.2)
    shade_paragraph(p, fill)
    r = p.add_run("注意  ")
    set_run(r, size=10, bold=True, color=color)
    r2 = p.add_run(text)
    set_run(r2, size=10, color=DARK)
    return p


def table(headers, rows, widths):
    t = doc.add_table(rows=1, cols=len(headers))
    t.alignment = WD_TABLE_ALIGNMENT.CENTER
    t.style = "Table Grid"
    t.autofit = False
    for i, w in enumerate(widths):
        for cell in t.columns[i].cells:
            cell.width = Cm(w)
    for i, htext in enumerate(headers):
        cell = t.rows[0].cells[i]
        cell.width = Cm(widths[i])
        shade_cell(cell, "1F4E79")
        p = cell.paragraphs[0]
        p.paragraph_format.space_after = Pt(1)
        r = p.add_run(htext)
        set_run(r, size=9.5, bold=True, color=RGBColor(0xFF, 0xFF, 0xFF))
    for row in rows:
        cells = t.add_row().cells
        for i, val in enumerate(row):
            cells[i].width = Cm(widths[i])
            p = cells[i].paragraphs[0]
            p.paragraph_format.space_after = Pt(1)
            r = p.add_run(val)
            set_run(r, size=9.5)
    p = doc.add_paragraph()
    p.paragraph_format.space_after = Pt(2)
    return t


def set_page_number_footer(section):
    p = section.footer.paragraphs[0]
    p.alignment = WD_ALIGN_PARAGRAPH.CENTER
    r = p.add_run("OnePrint 0.3.155 刷机教程   ·   第 ")
    set_run(r, size=8.5, color=GREY)
    fld_begin = OxmlElement("w:fldChar")
    fld_begin.set(qn("w:fldCharType"), "begin")
    instr = OxmlElement("w:instrText")
    instr.set(qn("xml:space"), "preserve")
    instr.text = " PAGE "
    fld_end = OxmlElement("w:fldChar")
    fld_end.set(qn("w:fldCharType"), "end")
    r2 = p.add_run()
    set_run(r2, size=8.5, color=GREY)
    r2._r.append(fld_begin)
    r2._r.append(instr)
    r2._r.append(fld_end)
    r3 = p.add_run(" 页")
    set_run(r3, size=8.5, color=GREY)


doc = Document()
sec = doc.sections[0]
sec.page_width = Cm(21)
sec.page_height = Cm(29.7)
sec.left_margin = Cm(2.2)
sec.right_margin = Cm(2.2)
sec.top_margin = Cm(2.0)
sec.bottom_margin = Cm(2.0)
set_page_number_footer(sec)

# Normal style
style = doc.styles["Normal"]
style.font.name = LATIN
style.font.size = Pt(10.5)
style.font.color.rgb = DARK
style.element.rPr.rFonts.set(qn("w:eastAsia"), CN)

# Cover / title
p = doc.add_paragraph()
p.paragraph_format.space_before = Pt(40)
p.paragraph_format.space_after = Pt(4)
r = p.add_run("OnePrint")
set_run(r, size=30, bold=True, color=BLUE)
p = doc.add_paragraph()
p.paragraph_format.space_after = Pt(2)
r = p.add_run("0.3.155 刷机教程")
set_run(r, size=22, bold=True, color=DARK)
p = doc.add_paragraph()
p.paragraph_format.space_after = Pt(18)
r = p.add_run("官方工具 · ESP32-S3-N16S8 · 16 MB Flash / 8 MB PSRAM")
set_run(r, size=11, color=GREY)

p = doc.add_paragraph()
p.paragraph_format.space_after = Pt(4)
r = p.add_run("适用固件：OnePrint-0.3.155-full.bin / .app.bin / .espota")
set_run(r, size=10.5, color=DARK)

note("full 镜像会清空 NVS（Wi-Fi、管理密码、云端 token、USB/IP ACL 等），"
     "首次安装或救砖时使用；日常升级请用 app 或 espota。")

doc.add_paragraph()

# Contents
h1("目录")
for line in [
    "1. 准备",
    "2. 方式 A：Espressif Flash Download Tool",
    "3. 方式 B：esptool",
    "4. 方式 C：ESP-IDF idf.py",
    "5. 第一次启动",
    "6. OTA 升级",
    "7. 故障排查",
    "8. 地址速查",
    "9. 一句话总结",
]:
    body(line, space_after=2)

doc.add_page_break()

# 1
h1("1. 准备")
h2("板子与接线")
bullet("板子：ESP32-S3-N16S8（16 MB Flash / 8 MB PSRAM）。")
bullet("UART（CH343 串口）→ 接 PC，用于刷机、日志和供电。")
bullet("USB/OTG → 接打印机；刷机时不需要接。")
bullet("刷机只接 UART 口，请使用能传数据的 USB 线。")
h2("安装串口驱动")
body("设备管理器中应出现：")
code("端口 (COM 和 LPT)\n  USB-Enhanced-SERIAL CH343 (COM6)")
bullet("没有出现：安装 WCH CH343/CH34x 驱动，换 USB 线或 USB 口。")
bullet("记下 COM 号，下文以 COM6 为例。")
h2("进入下载模式")
body("ESP32-S3 通常能自动复位进入下载模式。若提示 Failed to connect：")
bullet("按住板上的 BOOT 键。")
bullet("点一下 RST/EN，或重新插拔 USB。")
bullet("松开 BOOT，再执行刷机命令。")
h2("刷机文件")
table(
    ["文件", "大小", "地址", "用途"],
    [
        ["OnePrint-0.3.155-full.bin", "16 MB", "0x0", "首次安装/救砖/恢复，会清 NVS"],
        ["OnePrint-0.3.155.app.bin", "约 2.2 MB", "0x20000", "串口只更新 app，保留 NVS"],
        ["OnePrint-0.3.155.espota", "约 2.2 MB", "OTA", "网页/命令行 OTA，保留 NVS"],
    ],
    [6.2, 2.4, 2.2, 5.8],
)
note("NVS 中保存 Wi-Fi、管理密码、云端 token、USB/IP ACL 等配置。"
     "full 会把 NVS 覆盖为 0xFF，刷完需要重新配网。")

# 2
h1("2. 方式 A：Espressif Flash Download Tool")
h2("下载与启动")
bullet("从 Espressif 官网下载 Flash Download Tool（Support → Download → Flash Download Tools）。")
bullet("解压后运行 flash_download_tool_*.exe。")
h2("配置")
body("1）芯片选择 ESP32-S3，工作模式 Develop，点击 OK。")
body("2）进入 SPIDownload 页面，勾选第一行并选择文件、填写地址：")
table(
    ["行", "文件", "地址"],
    [
        ["1", "OnePrint-0.3.155-full.bin", "0x0"],
    ],
    [1.6, 9.0, 3.0],
)
body("或者只更新 app：")
table(
    ["行", "文件", "地址"],
    [
        ["1", "OnePrint-0.3.155.app.bin", "0x20000"],
    ],
    [1.6, 9.0, 3.0],
)
body("也可以分别烧录四个文件（与 full 等价）：")
table(
    ["文件", "地址"],
    [
        ["bootloader/bootloader.bin", "0x0"],
        ["partition_table/partition-table.bin", "0x8000"],
        ["ota_data_initial.bin", "0xf000"],
        ["usb_host_probe.bin", "0x20000"],
    ],
    [10.6, 3.0],
)
body("3）右侧设置：")
code("SPI SPEED : 80MHz\nSPI MODE  : DIO\nFLASH SIZE: 16MB\nCOM       : COM6\nBAUD      : 460800（不稳定时改 115200）")
body("4）点击 START。若连接失败，按第 1 节 BOOT 方法重试。")
body("5）看到 FINISH 后按 RST 重启。")

# 3
h1("3. 方式 B：esptool")
h2("安装")
code("pip install esptool\npython -m esptool version")
body("新版是 esptool（命令 write-flash），旧版是 esptool.py（命令 write_flash），参数相同。")
h2("烧 full（首次/恢复，会清 NVS）")
code("python -m esptool --chip esp32s3 -p COM6 -b 460800 write-flash \\\n"
     "  --flash-mode dio --flash-freq 80m --flash-size 16MB \\\n"
     "  0x0 OnePrint-0.3.155-full.bin")
h2("只烧 app（保留 NVS）")
code("python -m esptool --chip esp32s3 -p COM6 -b 460800 write-flash \\\n"
     "  --flash-mode dio --flash-freq 80m --flash-size 16MB \\\n"
     "  0x20000 OnePrint-0.3.155.app.bin")
h2("分别烧四个文件")
code("python -m esptool --chip esp32s3 -p COM6 -b 460800 write-flash \\\n"
     "  --flash-mode dio --flash-freq 80m --flash-size 16MB \\\n"
     "  0x0     bootloader/bootloader.bin \\\n"
     "  0x8000  partition_table/partition-table.bin \\\n"
     "  0xf000  ota_data_initial.bin \\\n"
     "  0x20000 usb_host_probe.bin")
h2("常用参数")
bullet("-b 115200：波特率不稳定时使用。")
bullet("--before default-reset --after hard-reset：默认行为，一般无需显式写。")
body("整片擦除（会清 NVS 和 OTA 记录）：")
code("python -m esptool --chip esp32s3 -p COM6 erase-flash")

# 4
h1("4. 方式 C：ESP-IDF idf.py")
body("已有 ESP-IDF 工程时：")
code("idf.py -p COM6 -b 460800 flash\nidf.py -p COM6 monitor")
bullet("idf.py flash 只烧 app（以及构建产物需要的 bootloader/分区表），保留 NVS。")
bullet("需要整片恢复时，仍用第 3 节的 esptool + full。")
bullet("idf.py -p COM6 erase-flash 可整片擦除。")

# 5
h1("5. 第一次启动")
bullet("刷完后按 RST，或重新插拔 USB。")
bullet("串口应看到启动日志，最后出现 IP 地址。")
bullet("首次开机进入 Wi-Fi 配网热点（OnePrint-...），用手机或电脑连接并按提示配置。")
bullet("配网完成后访问设备 IP，例如 http://192.168.3.151。")
body("验证：")
code("http://<设备IP>/api/state")
body("应看到 printer、scan.scanner=true、usbip 状态，以及固件版本 0.3.155。")

# 6
h1("6. OTA 升级")
body("OTA 使用签名包 ota/OnePrint-0.3.155.espota，保留 NVS 和配置。")
h2("网页升级")
bullet("浏览器打开设备页面。")
bullet("进入固件更新 / OTA。")
bullet("选择 OnePrint-0.3.155.espota 上传。")
bullet("设备校验签名和版本（必须比当前版本新），写入备用 OTA 分区。")
bullet("重启后确认；确认失败会自动回滚。")
h2("命令行升级")
code("python tools/signed_ota.py <设备IP> ota/OnePrint-0.3.155.espota")
bullet("设备启用了 LAN token 时追加 --token <token>。")
bullet("脚本只 POST 一次，不会自动重试。")
bullet("升级后设备切换 OTA 分区并重启，确认成功后版本变为 0.3.155。")
note("OTA 要求包版本严格大于当前版本。当前 0.3.152 可直接升 0.3.155；"
     "同版本不能重复安装。")

# 7
h1("7. 故障排查")
h2("找不到 COM 口")
bullet("确认用的是板子的 UART USB-C，不是 USB/OTG。")
bullet("安装 CH343 驱动，换数据线。")
bullet("设备管理器应出现 USB-Enhanced-SERIAL CH343。")
h2("Failed to connect / 同步失败")
bullet("按第 1 节进入下载模式（BOOT + RST）。")
bullet("降低波特率：-b 115200。")
bullet("确认 COM 号正确，关闭占用串口的程序（串口助手、监视器）。")
h2("刷完启动不了 / 反复重启")
bullet("用 full 整片重刷。")
bullet("必要时先 erase-flash 再刷 full。")
bullet("full 会清 NVS，刷完要重新配网。")
h2("OTA 失败")
bullet("版本必须更新（0.3.155 > 当前版本）。")
bullet("espota 必须由对应私钥签名，设备公钥不匹配会被拒绝。")
bullet("设备需联网且 OTA 授权已通过。")
bullet("查看 /update/status 的返回码与原因。")
h2("刷机后 USB/IP 或扫描异常")
bullet("确认使用的是本发布包固件。")
bullet("本地网页扫描应可用；Windows 厂商 WIA/TWAIN 经 USB/IP 仍未验证（见 README 已知限制）。")
bullet("USB/IP 是明文，只在可信 LAN 使用或启用 ACL。")

# 8
h1("8. 地址速查")
table(
    ["区域", "地址"],
    [
        ["bootloader", "0x0"],
        ["分区表", "0x8000"],
        ["NVS", "0x9000（full 会覆盖，app/OTA 保留）"],
        ["otadata", "0xf000"],
        ["app（ota_0）", "0x20000"],
    ],
    [4.6, 9.0],
)
body("Flash 参数固定为：")
code("--flash-mode dio --flash-freq 80m --flash-size 16MB")

# 9
h1("9. 一句话总结")
bullet("第一次 / 救砖：刷 full 到 0x0（会清配置，刷完重新配网）。")
bullet("串口升级：刷 app 到 0x20000（保留配置）。")
bullet("日常升级：用 espota 走网页或 signed_ota.py（保留配置）。")

doc.save(OUT)
print("saved", OUT)
