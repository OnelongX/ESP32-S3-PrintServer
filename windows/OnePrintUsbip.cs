using System;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Reflection;
using System.Text;
using System.Windows.Forms;

namespace OnePrintUsbip
{
    internal static class Program
    {
        [STAThread]
        private static int Main(string[] args)
        {
            if (args.Length > 0 && args[0] == "--selftest") return SelfTest();
            if (args.Length > 0 && args[0] == "--clean-whatif") return CleanWhatIf();
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            Application.Run(new MainForm());
            return 0;
        }

        internal static string ScriptPath()
        {
            string dir = Path.Combine(Path.GetTempPath(), "OnePrintUsbip");
            Directory.CreateDirectory(dir);
            string path = Path.Combine(dir, "install-oneprint-usbip.ps1");
            Assembly asm = Assembly.GetExecutingAssembly();
            string res = null;
            foreach (string n in asm.GetManifestResourceNames())
            {
                if (n.EndsWith("install-oneprint-usbip.ps1", StringComparison.OrdinalIgnoreCase)) { res = n; break; }
            }
            if (res == null) throw new InvalidOperationException("embedded installer missing");
            using (Stream s = asm.GetManifestResourceStream(res))
            using (FileStream f = File.Create(path)) { s.CopyTo(f); }
            return path;
        }

        internal static string PowerShell()
        {
            string p = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System),
                                    @"WindowsPowerShell\v1.0\powershell.exe");
            return File.Exists(p) ? p : "powershell.exe";
        }

        internal static string UsbipPath()
        {
            string a = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles),
                                    @"USBip\usbip.exe");
            if (File.Exists(a)) return a;
            string b = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86),
                                    @"USBip\usbip.exe");
            return File.Exists(b) ? b : null;
        }

        private static int RunCapture(string args, string logPath)
        {
            ProcessStartInfo psi = new ProcessStartInfo(PowerShell(),
                "-NoProfile -ExecutionPolicy Bypass -File \"" + ScriptPath() + "\" " + args);
            psi.UseShellExecute = false;
            psi.CreateNoWindow = true;
            psi.RedirectStandardOutput = true;
            psi.RedirectStandardError = true;
            using (Process p = Process.Start(psi))
            {
                string output = p.StandardOutput.ReadToEnd();
                string error = p.StandardError.ReadToEnd();
                p.WaitForExit();
                File.WriteAllText(logPath, output + error, Encoding.UTF8);
                return p.ExitCode;
            }
        }

        private static int SelfTest()
        {
            string script = null;
            try { script = ScriptPath(); } catch { }
            string usbip = UsbipPath();
            string log = Path.Combine(Path.GetTempPath(), @"OnePrintUsbip\selftest.txt");
            string report = "script=" + (script != null && File.Exists(script) ? script : "missing") + Environment.NewLine +
                            "usbip=" + (usbip != null ? usbip : "missing") + Environment.NewLine +
                            "powershell=" + PowerShell() + Environment.NewLine;
            File.WriteAllText(log, report, Encoding.UTF8);
            return (script != null && File.Exists(script)) ? 0 : 1;
        }

        private static int CleanWhatIf()
        {
            string log = Path.Combine(Path.GetTempPath(), @"OnePrintUsbip\clean.txt");
            return RunCapture("-Clean -WhatIf", log);
        }
    }

    internal sealed class MainForm : Form
    {
        private readonly TextBox device = new TextBox();
        private readonly TextBox log = new TextBox();
        private readonly Label status = new Label();
        private readonly Button install = new Button();
        private readonly Button installTest = new Button();
        private readonly Button detach = new Button();
        private readonly Button cleanPreview = new Button();
        private readonly Button clean = new Button();
        private readonly Button admin = new Button();
        private readonly Button printers = new Button();

        public MainForm()
        {
            Text = "OnePrint USB/IP";
            ClientSize = new Size(700, 500);
            MinimumSize = new Size(620, 420);
            StartPosition = FormStartPosition.CenterScreen;

            Label ip = new Label();
            ip.Text = "设备 IP";
            ip.SetBounds(12, 15, 60, 20);
            Controls.Add(ip);

            device.SetBounds(80, 12, 180, 24);
            device.Text = "192.168.3.151";
            Controls.Add(device);

            status.SetBounds(275, 15, 410, 20);
            status.Text = "检查 usbip-win2 ...";
            Controls.Add(status);

            Configure(install, "安装 / 附加", 12, 48, 100);
            install.Click += delegate { Run("-Device " + Quote(device.Text), "安装 / 附加"); };
            Configure(installTest, "安装 + 测试页", 120, 48, 110);
            installTest.Click += delegate { Run("-Device " + Quote(device.Text) + " -TestPage", "安装 + 测试页"); };
            Configure(detach, "Detach", 238, 48, 90);
            detach.Click += delegate { Run("-Device " + Quote(device.Text) + " -Detach", "Detach"); };
            Configure(cleanPreview, "清理预览", 336, 48, 100);
            cleanPreview.Click += delegate { Run("-Clean -WhatIf", "清理队列预览"); };
            Configure(clean, "清理队列", 444, 48, 100);
            clean.Click += delegate { Run("-Clean", "清理 USBIP 队列"); };
            Configure(admin, "以管理员重启", 552, 48, 120);
            admin.Click += delegate { RestartAdmin(); };

            log.SetBounds(12, 85, 676, 370);
            log.Multiline = true;
            log.ReadOnly = true;
            log.ScrollBars = ScrollBars.Vertical;
            log.BackColor = Color.White;
            Controls.Add(log);

            Configure(printers, "打印机设置", 12, 465, 100);
            printers.Click += delegate { Process.Start("control.exe", "printers"); };

            string usbip = Program.UsbipPath();
            status.Text = usbip == null ? "usbip-win2 未安装（先安装 USBip）" : "usbip-win2: " + usbip;
        }

        private void Configure(Button button, string text, int x, int y, int width)
        {
            button.Text = text;
            button.SetBounds(x, y, width, 26);
            Controls.Add(button);
        }

        private static string Quote(string text)
        {
            return "\"" + text.Trim().Replace("\"", "") + "\"";
        }

        private void SetBusy(bool busy)
        {
            install.Enabled = !busy;
            installTest.Enabled = !busy;
            detach.Enabled = !busy;
            cleanPreview.Enabled = !busy;
            clean.Enabled = !busy;
            admin.Enabled = !busy;
            status.Text = busy ? "运行中 ..." : (Program.UsbipPath() == null ? "usbip-win2 未安装" : "就绪");
        }

        private void Log(string line)
        {
            if (log.InvokeRequired) { log.BeginInvoke(new Action<string>(Log), line); return; }
            log.AppendText(line + Environment.NewLine);
        }

        private void Run(string args, string label)
        {
            if (args.IndexOf("-Clean", StringComparison.Ordinal) < 0 && device.Text.Trim().Length == 0)
            {
                Log("请填写设备 IP。");
                return;
            }
            SetBusy(true);
            Log("> " + label);
            ProcessStartInfo psi = new ProcessStartInfo(Program.PowerShell(),
                "-NoProfile -ExecutionPolicy Bypass -File \"" + Program.ScriptPath() + "\" " + args);
            psi.UseShellExecute = false;
            psi.CreateNoWindow = true;
            psi.RedirectStandardOutput = true;
            psi.RedirectStandardError = true;
            Process p = new Process();
            p.StartInfo = psi;
            p.EnableRaisingEvents = true;
            p.OutputDataReceived += delegate(object s, DataReceivedEventArgs e) { if (e.Data != null) Log(e.Data); };
            p.ErrorDataReceived += delegate(object s, DataReceivedEventArgs e) { if (e.Data != null) Log(e.Data); };
            p.Exited += delegate
            {
                if (IsDisposed) return;
                try { BeginInvoke(new Action(delegate { SetBusy(false); Log("退出码 " + p.ExitCode); })); }
                catch (ObjectDisposedException) { }
            };
            p.Start();
            p.BeginOutputReadLine();
            p.BeginErrorReadLine();
        }

        private void RestartAdmin()
        {
            try
            {
                ProcessStartInfo psi = new ProcessStartInfo(Application.ExecutablePath);
                psi.UseShellExecute = true;
                psi.Verb = "runas";
                Process.Start(psi);
                Close();
            }
            catch (Exception ex) { Log("管理员重启失败: " + ex.Message); }
        }
    }
}
