import Printer from '@lucide/svelte/icons/printer';
import ScanLine from '@lucide/svelte/icons/scan-line';
import FolderOpen from '@lucide/svelte/icons/folder-open';
import Layers from '@lucide/svelte/icons/layers';
import Settings from '@lucide/svelte/icons/settings';

import Dashboard from '@lucide/svelte/icons/layout-dashboard';
import ListChecks from '@lucide/svelte/icons/list-checks';
import MonitorCog from '@lucide/svelte/icons/monitor-cog';
import Wrench from '@lucide/svelte/icons/wrench';
import Grid from '@lucide/svelte/icons/grid-2x2';

export const sections = [
  { id: '', label: '工作台', icon: Dashboard, hint: '设备状态与快捷操作' },
  { id: 'printer', label: '文件打印', icon: Printer, hint: '选择 PDF 或图片，设置打印选项' },
  { id: 'scanner', label: '网页扫描', icon: ScanLine, hint: '选择纸张和分辨率，预览扫描件' },
  { id: 'history', label: '任务记录', icon: ListChecks, hint: '查看打印和扫描记录' },
  { id: 'files', label: '本地文件', icon: FolderOpen, hint: '查看上传文件和扫描件' },
  { id: 'process', label: '文档处理', icon: Layers, hint: '裁剪、旋转、拼证件或导出 PDF' },
  { id: 'printers', label: '打印机管理', icon: MonitorCog, hint: '打印机、驱动与耗材' },
  { id: 'settings', label: '设备设置', icon: Settings, hint: '打印质量、灯光、网络与访问权限' },
  { id: 'maintenance', label: '维护与更新', icon: Wrench, hint: '固件升级、设备健康与恢复' },
  { id: 'more', label: '更多', icon: Grid, hint: '' },
] as const;

export const groups = [
  { title: '日常工作', items: sections.slice(0, 4) },
  { title: '文件与工具', items: sections.slice(4, 6) },
  { title: '设备与系统', items: sections.slice(6, 9) },
];
export const shortcuts = [sections[0], sections[1], sections[2], sections[4], sections[9]];
