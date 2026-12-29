using System;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using Microsoft.Win32;

namespace OnePrintTray
{
    internal enum State { Disconnected, Attaching, Ready, Paused, Error }

    internal static class Program
    {
        private static Mutex mutex;

        [STAThread]
        private static int Main(string[] args)
        {
            if (args.Length > 0 && args[0] == "--selftest") return SelfTest();
            if (args.Length > 0 && args[0] == "--status") return StatusDump();
            if (args.Length > 0 && args[0] == "--clean-whatif") return CleanWhatIf();
            if (args.Length > 0 && args[0] == "--discover") return DiscoverCli();
            bool created;
            mutex = new Mutex(true, "OnePrintTray", out created);
            if (!created)
            {
                try { created = mutex.WaitOne(3000); }
                catch (AbandonedMutexException) { created = true; }
            }
            if (!created) { MessageBox.Show("OnePrint 已在运行。", "OnePrint"); return 0; }
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            bool autoAttach = !(args.Length > 0 && args[0] == "--no-attach");
            TrayApp app = new TrayApp(autoAttach);
            Application.Run(app);
            GC.KeepAlive(mutex);
            return 0;
        }

        internal static int DiscoverCli()
        {
            // No hardcoded address: discovery only, so a machine without
            // config.ini never probes somebody else's LAN.
            OnePrintTarget t = AirUsbDiscovery.Discover(3000, "");
            string text = t == null || string.IsNullOrEmpty(t.Host)
                ? "no OnePrint AirUSB device found (_usbip._tcp)"
                : "host=" + t.Host + " port=" + t.Port + " busid=" + t.BusId + " model=" + (t.Model ?? "?");
            try { File.WriteAllText(Path.Combine(BaseDir(), "discover.txt"), text + Environment.NewLine, Encoding.UTF8); } catch { }
            Console.WriteLine(text);
            return t == null || string.IsNullOrEmpty(t.Host) ? 1 : 0;
        }

        internal static string BaseDir()
        {
            string dir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "OnePrint");
            Directory.CreateDirectory(dir);
            return dir;
        }

        internal static string PowerShell()
        {
            string p = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System),
                                    @"WindowsPowerShell\v1.0\powershell.exe");
            return File.Exists(p) ? p : "powershell.exe";
        }

        internal static string UsbipPath()
        {
            string a = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), @"USBip\usbip.exe");
            if (File.Exists(a)) return a;
            string b = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86), @"USBip\usbip.exe");
            return File.Exists(b) ? b : null;
        }

        internal static string EnsureScript()
        {
            string path = Path.Combine(BaseDir(), "install.ps1");
            Assembly asm = Assembly.GetExecutingAssembly();
            string res = null;
            foreach (string n in asm.GetManifestResourceNames())
                if (n.EndsWith("install-oneprint-usbip.ps1", StringComparison.OrdinalIgnoreCase)) { res = n; break; }
            if (res != null)
            {
                using (Stream s = asm.GetManifestResourceStream(res))
                using (FileStream f = File.Create(path)) { s.CopyTo(f); }
            }
            return path;
        }

        private static int SelfTest()
        {
            string script = EnsureScript();
            string usbip = UsbipPath();
            string log = Path.Combine(BaseDir(), "selftest.txt");
            File.WriteAllText(log,
                "script=" + (File.Exists(script) ? script : "missing") + Environment.NewLine +
                "usbip=" + (usbip != null ? usbip : "missing") + Environment.NewLine +
                "powershell=" + PowerShell() + Environment.NewLine, Encoding.UTF8);
            return File.Exists(script) && usbip != null ? 0 : 1;
        }

        private static int StatusDump()
        {
            string log = Path.Combine(BaseDir(), "status.txt");
            string exe = UsbipPath();
            if (exe == null) { File.WriteAllText(log, "usbip.exe not found", Encoding.UTF8); return 1; }
            string output;
            int code = RunProcess(exe, "port", 30000, out output);
            OnePrintTarget t = AirUsbDiscovery.Discover(1500, "");
            string airusb = t == null ? "airusb=none"
                : "airusb=" + t.Host + " port=" + t.Port + " busid=" + t.BusId + " model=" + (t.Model ?? "?");
            File.WriteAllText(log, output + Environment.NewLine + airusb, Encoding.UTF8);
            return code == 0 ? 0 : 1;
        }

        private static int CleanWhatIf()
        {
            string log = Path.Combine(BaseDir(), "clean.txt");
            string output;
            int code = RunProcess(PowerShell(),
                "-NoProfile -ExecutionPolicy Bypass -File \"" + EnsureScript() + "\" -Clean -WhatIf",
                120000, out output);
            File.WriteAllText(log, output, Encoding.UTF8);
            return code;
        }

        internal static int RunProcess(string file, string args, int timeoutMs, out string output)
        {
            ProcessStartInfo psi = new ProcessStartInfo(file, args);
            psi.UseShellExecute = false;
            psi.CreateNoWindow = true;
            psi.RedirectStandardOutput = true;
            psi.RedirectStandardError = true;
            StringBuilder stdout = new StringBuilder();
            StringBuilder stderr = new StringBuilder();
            using (Process p = new Process())
            {
                p.StartInfo = psi;
                p.OutputDataReceived += delegate(object sender, DataReceivedEventArgs ev)
                {
                    if (ev.Data != null) lock (stdout) stdout.AppendLine(ev.Data);
                };
                p.ErrorDataReceived += delegate(object sender, DataReceivedEventArgs ev)
                {
                    if (ev.Data != null) lock (stderr) stderr.AppendLine(ev.Data);
                };
                p.Start();
                p.BeginOutputReadLine();
                p.BeginErrorReadLine();
                bool done = p.WaitForExit(timeoutMs);
                if (done) p.WaitForExit();
                else { try { p.Kill(); } catch { } }
                lock (stdout) lock (stderr) output = stdout.ToString() + stderr.ToString();
                return done ? p.ExitCode : -1;
            }
        }
    }

    internal sealed class TrayApp : ApplicationContext
    {
        private readonly string logPath;
        private readonly string configPath;
        private readonly string scriptPath;
        private readonly NotifyIcon tray = new NotifyIcon();
        private readonly ContextMenuStrip menu = new ContextMenuStrip();
        private readonly ToolStripMenuItem statusItem = new ToolStripMenuItem();
        private readonly ToolStripMenuItem connectItem = new ToolStripMenuItem("重新连接");
        private readonly ToolStripMenuItem detachItem = new ToolStripMenuItem("断开并暂停");
        private readonly ToolStripMenuItem testItem = new ToolStripMenuItem("打印测试页");
        private readonly ToolStripMenuItem printersItem = new ToolStripMenuItem("打开打印机");
        private readonly ToolStripMenuItem cleanPreviewItem = new ToolStripMenuItem("清理预览");
        private readonly ToolStripMenuItem cleanItem = new ToolStripMenuItem("清理队列");
        private readonly ToolStripMenuItem discoverItem = new ToolStripMenuItem("重新发现 AirUSB");
        private readonly ToolStripMenuItem repairDiscoveryItem = new ToolStripMenuItem("修复 AirUSB 发现（防火墙）");
        private readonly ToolStripMenuItem settingsItem = new ToolStripMenuItem("设置...");
        private readonly ToolStripMenuItem autostartItem = new ToolStripMenuItem("开机启动");
        private readonly ToolStripMenuItem logItem = new ToolStripMenuItem("查看日志");
        private readonly ToolStripMenuItem adminItem = new ToolStripMenuItem("以管理员重启");
        private readonly ToolStripMenuItem exitItem = new ToolStripMenuItem("退出");
        private readonly System.Windows.Forms.Timer timer = new System.Windows.Forms.Timer();
        private readonly Form marshal = new Form();
        private readonly Icon[] icons = new Icon[5];
        private readonly IntPtr[] iconHandles = new IntPtr[5];
        private readonly object logLock = new object();
        private volatile bool busy;
        private volatile bool paused;
        // Empty until config.ini or the tray dialog sets it; an unset address
        // must never probe a developer's LAN.
        private string device = "";
        private string busid = "1-1";
        private bool autostart;
        private State state = State.Disconnected;

        public TrayApp(bool autoAttach)
        {
            string dir = Program.BaseDir();
            logPath = Path.Combine(dir, "oneprint.log");
            configPath = Path.Combine(dir, "config.ini");
            scriptPath = Program.EnsureScript();
            try { if (File.Exists(logPath) && new FileInfo(logPath).Length > 1024 * 1024) File.Delete(logPath); } catch { }
            LoadConfig();
            CreateIcons();
            BuildMenu();
            marshal.ShowInTaskbar = false;
            marshal.FormBorderStyle = FormBorderStyle.None;
            marshal.WindowState = FormWindowState.Minimized;
            IntPtr handle = marshal.Handle;
            tray.Icon = icons[(int)State.Disconnected];
            tray.Text = "OnePrint: 未连接";
            tray.ContextMenuStrip = menu;
            tray.DoubleClick += delegate { OpenPrinters(); };
            tray.Visible = true;
            timer.Interval = 10000;
            timer.Tick += delegate { if (!busy && !paused) ThreadPool.QueueUserWorkItem(delegate { Check(); }); };
            if (autoAttach)
            {
                timer.Start();
                ThreadPool.QueueUserWorkItem(delegate { Attach(); });
            }
            else
            {
                SetState(State.Paused, "手动模式");
            }
        }

        private void LoadConfig()
        {
            try
            {
                if (!File.Exists(configPath)) return;
                foreach (string line in File.ReadAllLines(configPath))
                {
                    int eq = line.IndexOf('=');
                    if (eq < 0) continue;
                    string key = line.Substring(0, eq).Trim();
                    string value = line.Substring(eq + 1).Trim();
                    if (key == "ip" && value.Length > 0) device = value;
                    if (key == "busid" && value.Length > 0) busid = value;
                    if (key == "autostart") autostart = value == "1";
                }
            }
            catch { }
        }

        private void SaveConfig()
        {
            try { File.WriteAllText(configPath, "ip=" + device + Environment.NewLine + "busid=" + busid + Environment.NewLine + "autostart=" + (autostart ? "1" : "0") + Environment.NewLine, Encoding.UTF8); }
            catch { }
        }

        private void BuildMenu()
        {
            statusItem.Enabled = false;
            statusItem.Text = "未连接";
            ToolStripSeparator sep1 = new ToolStripSeparator();
            ToolStripSeparator sep2 = new ToolStripSeparator();
            ToolStripSeparator sep3 = new ToolStripSeparator();
            connectItem.Click += delegate { paused = false; ThreadPool.QueueUserWorkItem(delegate { Attach(); }); };
            discoverItem.Click += delegate { paused = false; ThreadPool.QueueUserWorkItem(delegate { AutoHost(); Attach(); }); };
            repairDiscoveryItem.Click += delegate { ThreadPool.QueueUserWorkItem(delegate { RepairDiscovery(); }); };
            detachItem.Click += delegate { Detach(); };
            testItem.Click += delegate { TestPage(); };
            printersItem.Click += delegate { OpenPrinters(); };
            cleanPreviewItem.Click += delegate { RunClean(true); };
            cleanItem.Click += delegate { RunClean(false); };
            settingsItem.Click += delegate { ShowSettings(); };
            autostartItem.CheckOnClick = true;
            autostartItem.Checked = autostart;
            autostartItem.Click += delegate
            {
                autostart = autostartItem.Checked;
                SaveConfig();
                ApplyAutostart();
            };
            logItem.Click += delegate { ShowLog(); };
            adminItem.Click += delegate { RestartAdmin(); };
            exitItem.Click += delegate { Cleanup(); ExitThread(); };
            menu.Items.AddRange(new ToolStripItem[] {
                statusItem, sep1, connectItem, discoverItem, repairDiscoveryItem, detachItem, testItem, printersItem,
                sep2, cleanPreviewItem, cleanItem, settingsItem, autostartItem,
                logItem, adminItem, sep3, exitItem
            });
        }

        private void CreateIcons()
        {
            icons[0] = MakeIcon(Color.Gray, 0);       // disconnected
            icons[1] = MakeIcon(Color.Orange, 1);     // attaching
            icons[2] = MakeIcon(Color.SeaGreen, 2);   // ready
            icons[3] = MakeIcon(Color.SteelBlue, 3);  // paused
            icons[4] = MakeIcon(Color.Firebrick, 4);  // error
        }

        private Icon MakeIcon(Color color, int index)
        {
            Bitmap bmp = new Bitmap(16, 16);
            using (Graphics g = Graphics.FromImage(bmp))
            {
                g.SmoothingMode = System.Drawing.Drawing2D.SmoothingMode.AntiAlias;
                g.Clear(Color.Transparent);
                using (SolidBrush b = new SolidBrush(color)) g.FillEllipse(b, 1, 1, 14, 14);
                using (Pen p = new Pen(Color.White, 1.4f)) { g.DrawRectangle(p, 4, 6, 8, 5); g.DrawRectangle(p, 6, 3, 4, 3); }
            }
            IntPtr h = bmp.GetHicon();
            iconHandles[index] = h;
            bmp.Dispose();
            return Icon.FromHandle(h);
        }

        private void ApplyAutostart()
        {
            try
            {
                using (RegistryKey k = Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\Windows\CurrentVersion\Run", true))
                {
                    if (k == null) return;
                    if (autostart) k.SetValue("OnePrintTray", "\"" + Application.ExecutablePath + "\"");
                    else k.DeleteValue("OnePrintTray", false);
                }
            }
            catch (Exception ex) { Log("autostart: " + ex.Message); }
        }

        private void Post(Action action)
        {
            try
            {
                if (marshal.IsHandleCreated && !marshal.IsDisposed) marshal.BeginInvoke(action);
            }
            catch (ObjectDisposedException) { }
        }

        private void SetState(State s, string text)
        {
            if (marshal.InvokeRequired) { Post(delegate { SetState(s, text); }); return; }
            State old = state;
            state = s;
            tray.Icon = icons[(int)s];
            tray.Text = Clip("OnePrint: " + text);
            statusItem.Text = text;
            if (s == State.Ready && old != State.Ready)
                tray.ShowBalloonTip(3000, "OnePrint", "打印机已连接", ToolTipIcon.Info);
            else if (s == State.Error)
                tray.ShowBalloonTip(3000, "OnePrint", text, ToolTipIcon.Error);
            else if (s == State.Disconnected && old == State.Ready)
                tray.ShowBalloonTip(3000, "OnePrint", "连接已断开", ToolTipIcon.Warning);
        }

        private static string Clip(string text)
        {
            return text.Length <= 63 ? text : text.Substring(0, 60) + "...";
        }

        private void AutoHost()
        {
            OnePrintTarget t = AirUsbDiscovery.Discover(2500, device);
            if (t == null || string.IsNullOrEmpty(t.Host)) { Log("airusb: no _usbip._tcp record; keeping " + device); return; }
            device = t.Host;
            busid = string.IsNullOrEmpty(t.BusId) ? "1-1" : t.BusId;
            SaveConfig();
            Log("airusb: host=" + device + " busid=" + busid + " model=" + (t.Model ?? "?"));
        }

        private void RepairDiscovery()
        {
            ThreadPool.QueueUserWorkItem(delegate
            {
                string output;
                int code = RunProcessElevated(Program.PowerShell(),
                    "-NoProfile -ExecutionPolicy Bypass -File \"" + scriptPath + "\" -FixDiscovery", 120000, out output);
                Log("fix discovery exit=" + code + Environment.NewLine + output);
                Post(delegate
                {
                    SetState(code == 0 ? State.Ready : State.Error,
                        code == 0 ? "发现修复已执行" : "发现修复失败（需要管理员）");
                });
            });
        }

        internal static int RunProcessElevated(string file, string args, int timeoutMs, out string output)
        {
            output = "";
            try
            {
                ProcessStartInfo psi = new ProcessStartInfo(file, args);
                psi.Verb = "runas";
                psi.UseShellExecute = true;
                psi.WindowStyle = ProcessWindowStyle.Hidden;
                using (Process p = Process.Start(psi))
                {
                    if (p == null) return 1;
                    if (!p.WaitForExit(timeoutMs)) return 124;
                    return p.ExitCode;
                }
            }
            catch (Exception ex)
            {
                output = ex.Message;
                return 1;
            }
        }

        private bool IsCanonPrinter()
        {
            string host = (device ?? "").Trim();
            if (host.Length == 0) return false;
            try
            {
                System.Net.HttpWebRequest req = (System.Net.HttpWebRequest)System.Net.WebRequest.Create("http://" + host + "/api/usb-printer");
                req.Timeout = 2500;
                req.ReadWriteTimeout = 2500;
                using (System.Net.WebResponse resp = req.GetResponse())
                using (Stream s = resp.GetResponseStream())
                using (StreamReader sr = new StreamReader(s, Encoding.UTF8))
                {
                    string json = sr.ReadToEnd();
                    if (json.IndexOf("\"connected\":true", StringComparison.OrdinalIgnoreCase) < 0)
                        return false;
                    if (json.IndexOf("\"vid\":1193,", StringComparison.OrdinalIgnoreCase) < 0)
                        return false;
                    return json.IndexOf("\"pid\":5997,", StringComparison.OrdinalIgnoreCase) >= 0
                        || json.IndexOf("\"driver\":\"canon-mg2500\"", StringComparison.OrdinalIgnoreCase) >= 0
                        || json.IndexOf("MG25", StringComparison.OrdinalIgnoreCase) >= 0;
                }
            }
            catch (System.Net.WebException wex)
            {
                System.Net.HttpWebResponse httpResp = wex.Response as System.Net.HttpWebResponse;
                if (httpResp == null || httpResp.StatusCode != System.Net.HttpStatusCode.NotFound)
                    return false;
            }
            catch { return false; }

            try
            {
                System.Net.HttpWebRequest req = (System.Net.HttpWebRequest)System.Net.WebRequest.Create("http://" + host + "/api/state");
                req.Timeout = 2500;
                req.ReadWriteTimeout = 2500;
                using (System.Net.WebResponse resp = req.GetResponse())
                using (Stream s = resp.GetResponseStream())
                using (StreamReader sr = new StreamReader(s, Encoding.UTF8))
                {
                    string json = sr.ReadToEnd();
                    return json.IndexOf("Canon MG25", StringComparison.OrdinalIgnoreCase) >= 0
                        || json.IndexOf("MG2500", StringComparison.OrdinalIgnoreCase) >= 0
                        || json.IndexOf("MG2580", StringComparison.OrdinalIgnoreCase) >= 0;
                }
            }
            catch { return false; }
        }

        private void Attach()
        {
            if (busy || paused) return;
            busy = true;
            try
            {
                if (string.IsNullOrEmpty((device ?? "").Trim())) AutoHost();
                if (string.IsNullOrEmpty((device ?? "").Trim()))
                {
                    Post(delegate { SetState(State.Disconnected, "未发现设备（请检查局域网或设置 IP）"); });
                    return;
                }
                if (IsCanonPrinter())
                {
                    Post(delegate { SetState(State.Paused, "Canon MG25xx 不支持 USB/IP 挂载（会蓝屏），请直连 PC"); });
                    return;
                }
                Post(delegate { SetState(State.Attaching, "正在连接..."); });
                string output;
                int code = RunScript("-Device " + Quote(device) + " -BusId " + Quote(busid), out output);
                Log("attach exit=" + code + Environment.NewLine + output);
                if (code == 0)
                {
                    string queue = ParseQueue(output);
                    Post(delegate { SetState(State.Ready, queue != null ? "就绪: " + queue : "已连接"); });
                }
                else
                {
                    Post(delegate { SetState(State.Error, "连接失败（检查设备/usbip-win2）"); });
                }
            }
            finally { busy = false; }
        }

        private void Check()
        {
            if (busy || paused) return;
            string host = (device ?? "").Trim();
            if (host.Length == 0)
            {
                Attach();
                return;
            }
            busy = true;
            string output;
            int code = RunUsbip("port", out output);
            bool attached = code == 0 && FindPort(output, host) >= 0;
            busy = false;
            if (attached)
            {
                Post(delegate { if (state != State.Ready) SetState(State.Ready, "已连接"); });
                return;
            }
            Attach();
        }

        private void Detach()
        {
            paused = true;
            ThreadPool.QueueUserWorkItem(delegate
            {
                string output;
                RunUsbip("port", out output);
                int port = FindPort(output, device);
                if (port >= 0) RunUsbip("detach -p " + port, out output);
                Log("detach" + Environment.NewLine + output);
                Post(delegate { SetState(State.Paused, "已断开（暂停自动连接）"); });
            });
        }

        private void TestPage()
        {
            ThreadPool.QueueUserWorkItem(delegate
            {
                string output;
                int code = RunScript("-Device " + Quote(device) + " -TestPage", out output);
                Log("test page exit=" + code + Environment.NewLine + output);
                Post(delegate { SetState(code == 0 ? State.Ready : State.Error, code == 0 ? "测试页已发送" : "测试页失败"); });
            });
        }

        private void ShowSettings()
        {
            using (SettingsForm form = new SettingsForm(device, autostart))
            {
                if (form.ShowDialog() != DialogResult.OK) return;
                bool changed = form.Device != device;
                device = form.Device;
                autostart = form.Autostart;
                SaveConfig();
                ApplyAutostart();
                if (changed) { paused = false; ThreadPool.QueueUserWorkItem(delegate { Attach(); }); }
            }
        }

        private void OpenPrinters()
        {
            try { Process.Start("control.exe", "printers"); } catch { }
        }

        private static string Quote(string text)
        {
            return "\"" + text.Trim().Replace("\"", "") + "\"";
        }

        private static string ParseQueue(string output)
        {
            int i = output.IndexOf("Queue: ", StringComparison.Ordinal);
            if (i < 0) return null;
            string rest = output.Substring(i + 7).Trim();
            int p = rest.IndexOf(" (", StringComparison.Ordinal);
            if (p > 0) return rest.Substring(0, p);
            int nl = rest.IndexOf('\n');
            return (nl > 0 ? rest.Substring(0, nl) : rest).Trim();
        }

        private static bool IsHostChar(char c)
        {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '.' || c == '-';
        }

        private static bool LineMatchesHost(string line, string target)
        {
            int scheme = line.IndexOf("usbip://", StringComparison.OrdinalIgnoreCase);
            if (scheme >= 0)
            {
                int start = scheme + 8;
                bool bracketed = start < line.Length && line[start] == '[';
                if (bracketed) start++;
                int end = start;
                while (end < line.Length)
                {
                    char c = line[end];
                    if (bracketed ? c == ']' : (c == ':' || c == '/' || char.IsWhiteSpace(c))) break;
                    end++;
                }
                string uriHost = line.Substring(start, end - start);
                return string.Equals(uriHost, target, StringComparison.OrdinalIgnoreCase);
            }
            int pos = 0;
            while ((pos = line.IndexOf(target, pos, StringComparison.OrdinalIgnoreCase)) >= 0)
            {
                bool leftOk = pos == 0 || !IsHostChar(line[pos - 1]);
                int after = pos + target.Length;
                bool rightOk = after >= line.Length || !IsHostChar(line[after]);
                if (leftOk && rightOk) return true;
                pos = after;
            }
            return false;
        }

        private static int FindPort(string output, string host)
        {
            string target = (host ?? "").Trim().Trim('[', ']');
            if (target.Length == 0 || string.IsNullOrEmpty(output)) return -1;
            int port = -1;
            foreach (string raw in output.Split('\n'))
            {
                string line = raw.Trim();
                if (line.StartsWith("Port ", StringComparison.OrdinalIgnoreCase))
                {
                    int colon = line.IndexOf(':');
                    int n;
                    if (colon > 5 && int.TryParse(line.Substring(5, colon - 5).Trim(), out n)) port = n;
                }
                else if (port >= 0 && LineMatchesHost(line, target)) return port;
            }
            return -1;
        }

        private int RunScript(string args, out string output)
        {
            return Program.RunProcess(Program.PowerShell(),
                "-NoProfile -ExecutionPolicy Bypass -File \"" + scriptPath + "\" " + args, 180000, out output);
        }

        private int RunUsbip(string args, out string output)
        {
            string exe = Program.UsbipPath();
            if (exe == null) { output = "usbip.exe not found"; return -1; }
            return Program.RunProcess(exe, args, 60000, out output);
        }

        private void RunClean(bool preview)
        {
            ThreadPool.QueueUserWorkItem(delegate
            {
                string output;
                int code = RunScript(preview ? "-Clean -WhatIf" : "-Clean", out output);
                Log("clean exit=" + code + Environment.NewLine + output);
                Post(delegate
                {
                    ShowText(preview ? "清理预览" : "清理队列", output.Length > 0 ? output : "(无输出)");
                    if (code != 0) SetState(State.Error, "清理失败（可能需要管理员）");
                });
            });
        }

        private void ShowLog()
        {
            string text = "(无日志)";
            try
            {
                if (File.Exists(logPath)) text = File.ReadAllText(logPath);
            }
            catch (Exception ex) { text = ex.Message; }
            ShowText("OnePrint 日志", text);
        }

        private void ShowText(string title, string text)
        {
            using (TextViewForm form = new TextViewForm(title, text)) form.ShowDialog();
        }

        private void RestartAdmin()
        {
            string exe = Application.ExecutablePath;
            string command = "Start-Sleep -Seconds 2; Start-Process -FilePath '" +
                             exe.Replace("'", "''") + "' -Verb RunAs";
            try
            {
                ProcessStartInfo psi = new ProcessStartInfo(Program.PowerShell(),
                    "-NoProfile -Command \"" + command + "\"");
                psi.UseShellExecute = false;
                psi.CreateNoWindow = true;
                Process.Start(psi);
            }
            catch (Exception ex) { ShowText("管理员重启失败", ex.Message); return; }
            Cleanup();
            Environment.Exit(0);
        }

        private void Log(string text)
        {
            try
            {
                lock (logLock)
                {
                    File.AppendAllText(logPath,
                        DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss ") + text + Environment.NewLine, Encoding.UTF8);
                }
            }
            catch { }
        }

        private void Cleanup()
        {
            timer.Stop();
            tray.Visible = false;
            tray.Dispose();
            for (int i = 0; i < iconHandles.Length; i++)
                if (iconHandles[i] != IntPtr.Zero) DestroyIcon(iconHandles[i]);
            try { marshal.Dispose(); } catch { }
        }

        [DllImport("user32.dll", SetLastError = true)]
        private static extern bool DestroyIcon(IntPtr handle);
    }

    internal sealed class SettingsForm : Form
    {
        private readonly TextBox ip = new TextBox();
        private readonly CheckBox auto = new CheckBox();
        public string Device { get; private set; }
        public bool Autostart { get; private set; }

        public SettingsForm(string device, bool autostart)
        {
            Text = "OnePrint 设置";
            ClientSize = new Size(360, 150);
            FormBorderStyle = FormBorderStyle.FixedDialog;
            MaximizeBox = false;
            MinimizeBox = false;
            StartPosition = FormStartPosition.CenterScreen;

            Label label = new Label();
            label.Text = "设备 IP";
            label.SetBounds(16, 20, 60, 20);
            Controls.Add(label);
            ip.SetBounds(86, 17, 250, 24);
            ip.Text = device;
            Controls.Add(ip);

            auto.Text = "开机自动启动并连接";
            auto.SetBounds(86, 52, 250, 22);
            auto.Checked = autostart;
            Controls.Add(auto);

            Button ok = new Button();
            ok.Text = "保存";
            ok.SetBounds(156, 100, 90, 28);
            ok.Click += delegate
            {
                string value = ip.Text.Trim();
                if (value.Length == 0) { MessageBox.Show("请填写设备 IP。", "OnePrint"); return; }
                Device = value;
                Autostart = auto.Checked;
                DialogResult = DialogResult.OK;
                Close();
            };
            Controls.Add(ok);

            Button cancel = new Button();
            cancel.Text = "取消";
            cancel.SetBounds(254, 100, 90, 28);
            cancel.Click += delegate { DialogResult = DialogResult.Cancel; Close(); };
            Controls.Add(cancel);

            AcceptButton = ok;
            CancelButton = cancel;
        }
    }

    internal sealed class TextViewForm : Form
    {
        public TextViewForm(string title, string text)
        {
            Text = title;
            ClientSize = new Size(680, 460);
            StartPosition = FormStartPosition.CenterScreen;
            TextBox box = new TextBox();
            box.Multiline = true;
            box.ReadOnly = true;
            box.ScrollBars = ScrollBars.Both;
            box.WordWrap = false;
            box.Font = new Font("Consolas", 9f);
            box.SetBounds(8, 8, 664, 400);
            box.Text = text;
            Controls.Add(box);
            Button close = new Button();
            close.Text = "关闭";
            close.SetBounds(582, 418, 90, 28);
            close.Click += delegate { Close(); };
            Controls.Add(close);
            AcceptButton = close;
            CancelButton = close;
        }
    }
}
