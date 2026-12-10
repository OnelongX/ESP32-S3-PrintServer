# -*- coding: utf-8 -*-
"""OnePrint customer-facing upgrade guide (no command line)."""
import sys

from docx import Document
from docx.enum.table import WD_TABLE_ALIGNMENT
from docx.enum.text import WD_ALIGN_PARAGRAPH
from docx.oxml import OxmlElement
from docx.oxml.ns import qn
from docx.shared import Cm, Pt, RGBColor

OUT = sys.argv[1] if len(sys.argv) > 1 else "OnePrint-升级指南-普通用户版.docx"

CN = "微软雅黑"
LATIN = "Calibri"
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


def set_run(run, size=12, bold=False, color=DARK, font=LATIN, ea=CN):
    run.font.name = font
    run.font.size = Pt(size)
    run.font.bold = bold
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


def body(text, size=12, bold=False, color=DARK, space_after=6):
    p = doc.add_paragraph()
    p.paragraph_format.space_after = Pt(space_after)
    p.paragraph_format.line_spacing = 1.35
    r = p.add_run(text)
    set_run(r, size=size, bold=bold, color=color)
    return p


def bullet(text, size=12):
    p = doc.add_paragraph(style="List Bullet")
    p.paragraph_format.space_after = Pt(3)
    p.paragraph_format.line_spacing = 1.3
    r = p.add_run(text)
    set_run(r, size=size)
    return p


def step(n, text, size=12):
    p = doc.add_paragraph()
    p.paragraph_format.left_indent = Cm(0.75)
    p.paragraph_format.first_line_indent = Cm(-0.75)
    p.paragraph_format.space_after = Pt(5)
    p.paragraph_format.line_spacing = 1.3
    r = p.add_run(f"{n}. ")
    set_run(r, size=size, bold=True, color=BLUE)
    r2 = p.add_run(text)
    set_run(r2, size=size)
    return p


def h1(text):
    p = doc.add_heading(level=1)
    p.paragraph_format.space_before = Pt(16)
    p.paragraph_format.space_after = Pt(6)
    r = p.add_run(text)
    set_run(r, size=17, bold=True, color=BLUE)
    return p


def h2(text):
    p = doc.add_heading(level=2)
    p.paragraph_format.space_before = Pt(12)
    p.paragraph_format.space_after = Pt(4)
    r = p.add_run(text)
    set_run(r, size=13.5, bold=True, color=BLUE)
    return p


def note(text, fill="FFF2CC", color=RGBColor(0x7F, 0x60, 0x00)):
    p = doc.add_paragraph()
    p.paragraph_format.space_before = Pt(4)
    p.paragraph_format.space_after = Pt(8)
    p.paragraph_format.left_indent = Cm(0.2)
    p.paragraph_format.line_spacing = 1.3
    shade_paragraph(p, fill)
    r = p.add_run("提示  ")
    set_run(r, size=11, bold=True, color=color)
    r2 = p.add_run(text)
    set_run(r2, size=11)
    return p


def warn(text):
    p = doc.add_paragraph()
    p.paragraph_format.space_before = Pt(4)
    p.paragraph_format.space_after = Pt(8)
    p.paragraph_format.left_indent = Cm(0.2)
    p.paragraph_format.line_spacing = 1.3
    shade_paragraph(p, "FCE4D6")
    r = p.add_run("重要  ")
    set_run(r, size=11, bold=True, color=RGBColor(0xC0, 0x00, 0x00))
    r2 = p.add_run(text)
    set_run(r2, size=11)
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
        set_run(r, size=11, bold=True, color=RGBColor(0xFF, 0xFF, 0xFF))
    for row in rows:
        cells = t.add_row().cells
        for i, val in enumerate(row):
            cells[i].width = Cm(widths[i])
            p = cells[i].paragraphs[0]
            p.paragraph_format.space_after = Pt(1)
            r = p.add_run(val)
            set_run(r, size=11)
    p = doc.add_paragraph()
    p.paragraph_format.space_after = Pt(2)
    return t


def footer(section):
    p = section.footer.paragraphs[0]
    p.alignment = WD_ALIGN_PARAGRAPH.CENTER
    r = p.add_run("OnePrint 升级指南（普通用户版）   ·   第 ")
    set_run(r, size=9, color=GREY)
    b = OxmlElement("w:fldChar")
    b.set(qn("w:fldCharType"), "begin")
    i = OxmlElement("w:instrText")
    i.set(qn("xml:space"), "preserve")
    i.text = " PAGE "
    e = OxmlElement("w:fldChar")
    e.set(qn("w:fldCharType"), "end")
    r2 = p.add_run()
    set_run(r2, size=9, color=GREY)
    r2._r.append(b)
    r2._r.append(i)
    r2._r.append(e)
    r3 = p.add_run(" 页")
    set_run(r3, size=9, color=GREY)


doc = Document()
sec = doc.sections[0]
sec.page_width = Cm(21)
sec.page_height = Cm(29.7)
sec.left_margin = Cm(2.3)
sec.right_margin = Cm(2.3)
sec.top_margin = Cm(2.2)
sec.bottom_margin = Cm(2.2)
footer(sec)

style = doc.styles["Normal"]
style.font.name = LATIN
style.font.size = Pt(12)
style.font.color.rgb = DARK
style.element.get_or_add_rPr().get_or_add_rFonts().set(qn("w:eastAsia"), CN)

p = doc.add_paragraph()
p.paragraph_format.space_before = Pt(50)
p.paragraph_format.space_after = Pt(4)
r = p.add_run("OnePrint")
set_run(r, size=32, bold=True, color=BLUE)
p = doc.add_paragraph()
p.paragraph_format.space_after = Pt(4)
r = p.add_run("升级指南")
set_run(r, size=24, bold=True)
p = doc.add_paragraph()
p.paragraph_format.space_after = Pt(2)
r = p.add_run("普通用户版 · 不需要写代码")
set_run(r, size=14, color=GREY)
p = doc.add_paragraph()
p.paragraph_format.space_after = Pt(24)
r = p.add_run("适用版本：OnePrint 0.3.155")
set_run(r, size=12, color=DARK)

body("本指南只讲两种升级方式：")
body("① 用浏览器网页升级（最简单，推荐）", bold=True)
body("② 用 Espressif 官方 Flash Download Tool 刷机（图形界面，适合恢复/首次安装）", bold=True)
note("升级前请确认：设备已通电、电脑/手机和设备在同一个 Wi-Fi、升级文件来自官方发布包。"
     "升级过程中不要断电、不要关闭网页。")

doc.add_page_break()

h1("先选一种方式")
table(
    ["方式", "要不要装工具", "要不要 USB 线", "适合谁"],
    [
        ["网页升级", "不用", "不用", "大多数客户，推荐"],
        ["官方 Flash Download Tool", "要装", "要接", "设备连不上、首次安装、恢复"],
    ],
    [4.2, 3.2, 2.6, 6.2],
)
body("大多数人用第一种就够了。只有设备网页打不开、或者需要恢复设备时，才用第二种。")

h1("方式一：网页升级（推荐）")
body("不用装任何软件，也不用接 USB 线。")
h2("操作步骤")
step(1, "打开电脑或手机浏览器。")
step(2, "输入设备地址，例如 http://192.168.3.151，打开 OnePrint 页面。")
step(3, "找到“固件更新”或“升级”入口，点击进入。")
step(4, "点击“选择文件”，选择发布包里的 OnePrint-0.3.155.espota。")
step(5, "点击“上传/升级”，等待 2–3 分钟。")
step(6, "设备会自动重启，页面恢复后刷新一次。")
step(7, "在页面或“关于”里看到版本 0.3.155，就说明升级成功。")
note("网页升级会保留 Wi-Fi、密码和所有设置，不需要重新配网。")

h1("方式二：官方 Flash Download Tool")
body("这是 Espressif 官方的图形化刷机工具，全程点鼠标，不需要命令行。")
h2("准备")
bullet("一台 Windows 电脑。")
bullet("一根能传数据的 USB 线。")
bullet("官方 Flash Download Tool（在 Espressif 官网搜索 Flash Download Tool 下载）。")
bullet("发布包里的 OnePrint-0.3.155-full.bin（恢复/首次）或 OnePrint-0.3.155.app.bin（只更新）。")
h2("操作步骤")
step(1, "解压下载的 Flash Download Tool，双击 flash_download_tool_*.exe。")
step(2, "芯片选择 ESP32-S3，工作模式选择 Develop，点击 OK。")
step(3, "进入 SPIDownload 页面。")
step(4, "勾选第一行，点击右侧的“…”选择文件。")
body("   · 首次安装或恢复：选择 OnePrint-0.3.155-full.bin，地址填 0x0", size=11)
body("   · 只更新固件：选择 OnePrint-0.3.155.app.bin，地址填 0x20000", size=11)
step(5, "把右侧设置改成：SPI SPEED 80MHz、SPI MODE DIO、FLASH SIZE 16MB。")
step(6, "选择设备对应的 COM 口（在“设备管理器 → 端口”里看，例如 COM6），BAUD 选 460800。")
step(7, "点击 START，等待进度条完成并出现 FINISH。")
step(8, "按一下设备上的 RST 键，设备重启。")
warn("full 文件会把 Wi-Fi 和设置清空，刷完需要重新配网；只想保留设置请用 app 或网页升级。")
note("如果点 START 后提示连接失败：按住 BOOT 键，点一下 RST，松开 BOOT，再点 START。")

h1("三种文件怎么选")
table(
    ["文件", "用在哪里", "会不会清空设置"],
    [
        ["OnePrint-0.3.155.espota", "网页升级", "不会"],
        ["OnePrint-0.3.155.app.bin", "官方工具 + USB 线", "不会"],
        ["OnePrint-0.3.155-full.bin", "官方工具 + USB 线（首次/恢复）", "会，需要重新配网"],
    ],
    [7.2, 5.6, 4.0],
)

h1("常见问题")
h2("网页打不开 / 找不到设备")
bullet("确认手机或电脑和设备连的是同一个 Wi-Fi。")
bullet("确认设备已通电，重启设备后再试。")
bullet("换一个浏览器，或直接输入设备的 IP 地址。")
h2("官方工具找不到 COM 口")
bullet("换一根能传数据的 USB 线。")
bullet("安装 CH343 串口驱动（WCH 官网）。")
bullet("在“设备管理器 → 端口”里确认出现 USB-Enhanced-SERIAL CH343 (COMx)。")
h2("点 START 后连接失败")
bullet("按上面的方法按住 BOOT 再点 RST。")
bullet("把 BAUD 改成 115200 再试。")
bullet("关掉占用串口的其他软件。")
h2("升级失败 / 设备反复重启")
bullet("确认用的是发布包里的文件，没有改名或损坏。")
bullet("网页升级失败：重试一次；仍失败就用官方工具 + full 文件恢复。")
bullet("恢复后重新配网，再检查版本。")

h1("升级完成后")
bullet("打开设备网页，确认版本显示 0.3.155。")
bullet("打印一张测试页，确认打印正常。")
bullet("在网页里扫一页，确认扫描正常。")
bullet("如果使用 Windows 扫描，请以本机实际驱动支持为准；本地网页扫描不受影响。")

h1("一句话总结")
body("能打开设备网页，就用网页升级（.espota，保留设置）。", bold=True)
body("网页打不开或需要恢复，就用官方 Flash Download Tool + full 文件。", bold=True)
body("全程不需要写代码，也不需要命令行。", bold=True)

doc.save(OUT)
print("saved", OUT)
