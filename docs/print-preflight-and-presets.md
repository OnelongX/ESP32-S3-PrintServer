# 打印前缺字预检与打印预设

## 缺字预检（PDF）

浏览器自己把 PDF 渲染成点阵再发给打印机，所以 PDF 里**没有嵌入的字体**只能由
本机字体替代。中文文档一旦缺字，打印出来可能是空白或错字，而且没有任何报错。

`web/src/lib/preflight.ts` 在打开 PDF 后做一次字节级检查（不是完整 PDF 解析器）：

- 读取对象里的 `/Type /Font`、`/BaseFont`、`/FontDescriptor`、`/FontFile*`，
  以及 Type0 字体的 `/DescendantFonts`；
- 汇总嵌入/未嵌入的字体数量；
- 对 `SimSun`、`FangSong`、`STSong`、`微软雅黑` 等中文字体名给出更明确的提示；
- 字体藏在压缩对象流里时，退化为“全文字体 + `/FontFile` 是否存在”的判断，避免误报。

打印对话框在预览下方显示黄色提示，**只提示、不阻止打印**。检查失败（例如读取
文件出错）也不会影响打印。

## 打印预设

`web/src/lib/print-presets.ts` 保存命名的打印组合：

- 内容：纸张、缩放、方向、色彩、质量（份数不保存）；
- 最多 8 条，同名覆盖并移到最前，名称去空白、限 24 字；
- 存在浏览器 `localStorage` 的 `printPresets.v1`；存储不可用时静默跳过。

打印对话框新增“打印预设”一栏：选择后点“应用”，输入名称后点“保存当前设置”，
也可以删除选中预设。

## 测试

- `web/tests/preflight.test.ts`：嵌入/未嵌入、Type0 后代字体、无字体、对象流回退、
  非中文字体、PDF 名称转义；
- `web/tests/print-presets.test.ts`：名称清洗、脏数据回退、同名覆盖、上限淘汰、
  存储往返、存储异常不抛出。

`npm run test`、`npm run check` 均通过；`tools/preflight.ps1` 的 web 单测与
svelte-check 步骤覆盖这两项。

## 后续

预设目前保存在浏览器，不同设备/浏览器之间不同步。要在设备端（NVS + HTTP）
保存并跨设备同步，需要新增固件设置接口；未包含在本次改动中。
