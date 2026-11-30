import Printer from '@lucide/svelte/icons/printer';
import ScanLine from '@lucide/svelte/icons/scan-line';
import FolderOpen from '@lucide/svelte/icons/folder-open';
import Layers from '@lucide/svelte/icons/layers';
import Settings from '@lucide/svelte/icons/settings';

export const sections = [
  { id: 'printer', label: '文件打印', icon: Printer, hint: '选择 PDF 或图片，设置打印选项' },
  { id: 'scanner', label: '网页扫描', icon: ScanLine, hint: '选择纸张和分辨率，预览扫描件' },
  { id: 'files', label: '本地文件', icon: FolderOpen, hint: '查看上传文件和扫描件' },
  { id: 'process', label: '文档处理', icon: Layers, hint: '裁剪、旋转、拼证件或导出 PDF' },
  { id: 'settings', label: '设备设置', icon: Settings, hint: '修改打印机名称、网络地址与访问白名单' },
] as const;
