using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Collections.Specialized;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Runtime.CompilerServices;
using System.Text;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Threading;
using Drawing = System.Drawing;
using WinForms = System.Windows.Forms;

namespace NetPickUI;

public sealed class RuleItem : INotifyPropertyChanged
{
    private string _exe = "";
    private string _adapter = "";
    private bool _enabled = true;

    public string Exe
    {
        get => _exe;
        set { var v = value ?? ""; if (v == _exe) return; _exe = v; OnPropertyChanged(); }
    }

    // ComboBox pushes null/empty while items change — never let that wipe a rule's adapter.
    public string Adapter
    {
        get => _adapter;
        set { var v = (value ?? "").Trim(); if (v.Length == 0 || v == _adapter) return; _adapter = v; OnPropertyChanged(); }
    }

    public bool Enabled
    {
        get => _enabled;
        set { if (value == _enabled) return; _enabled = value; OnPropertyChanged(); }
    }

    public event PropertyChangedEventHandler PropertyChanged;
    private void OnPropertyChanged([CallerMemberName] string name = null)
        => PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));
}

public sealed class AdapterInfo
{
    public string Name { get; set; } = "";
    public string Description { get; set; } = "";
    public string Ip4 { get; set; } = "";
    public string Ip6 { get; set; } = "";
    public int IfIndex { get; set; }
    public bool IsUp { get; set; }
    public string IfIndexLabel => IfIndex > 0 ? "if " + IfIndex : "";
    public string SubLine => (string.IsNullOrEmpty(Ip4) ? "no IPv4" : Ip4) + " · " + (IsUp ? "up" : "down");
    public string Tooltip =>
        Name + "\n" + Description +
        "\nIPv4: " + (string.IsNullOrEmpty(Ip4) ? "-" : Ip4) +
        "\nIPv6: " + (string.IsNullOrEmpty(Ip6) ? "-" : Ip6) +
        "\nIfIndex: " + IfIndex;
}

public partial class MainWindow : Window, INotifyPropertyChanged
{
    private readonly string _appDir = AppContext.BaseDirectory;
    private string EnginePath => Path.Combine(_appDir, "NetPick.exe");
    private string ConfigPath => Path.Combine(_appDir, "netpick.ini");
    private string Probe64 => Path.Combine(_appDir, "probe64.exe");
    private string Probe32 => Path.Combine(_appDir, "probe32.exe");
    private static string StartupCmdPath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData),
        "Microsoft", "Windows", "Start Menu", "Programs", "Startup", "NetPick Guard.cmd");

    public ObservableCollection<AdapterInfo> Adapters { get; } = new();
    public ObservableCollection<string> AdapterChoices { get; } = new();
    public ObservableCollection<RuleItem> Rules { get; } = new();

    private AdapterInfo _selectedAdapter;
    public AdapterInfo SelectedAdapter
    {
        get => _selectedAdapter;
        set
        {
            if (ReferenceEquals(value, _selectedAdapter)) return;
            _selectedAdapter = value;
            OnPropertyChanged();
            NotifyTestState();
        }
    }

    private DispatcherTimer _saveTimer;
    private bool _loading;
    private bool _testing;
    private bool _guardRunning;
    private bool _stoppingGuard;
    private bool _exiting;
    private Process _guard;
    private string _lastSavedText;
    private WinForms.NotifyIcon _tray;
    private WinForms.ToolStripMenuItem _trayStart;
    private WinForms.ToolStripMenuItem _trayStop;

    public bool CanStartGuard => !_guardRunning;
    public bool CanStopGuard => _guardRunning;
    public bool CanTest => !_testing && SelectedAdapter != null && File.Exists(EnginePath);
    public string GuardStatus { get; private set; } = "Guard: band";
    public string StartupLabel { get; private set; } = "Startup: OFF";
    public Visibility AdminBadgeVisibility { get; private set; } = Visibility.Collapsed;

    public MainWindow()
    {
        InitializeComponent();
        DataContext = this;

        _saveTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(600) };
        _saveTimer.Tick += (s, e) => { _saveTimer.Stop(); SaveConfig(); };
        Rules.CollectionChanged += Rules_CollectionChanged;

        InitTray();
        RefreshAdapters(false);
        LoadConfig();

        Loaded += MainWindow_Loaded;
        StateChanged += (s, e) =>
        {
            if (RootBorder != null)
                RootBorder.BorderThickness = WindowState == WindowState.Maximized ? new Thickness(0) : new Thickness(1);
            if (MaxBtn != null)
                MaxBtn.Content = WindowState == WindowState.Maximized ? "\uE923" : "\uE922";
        };
    }

    private void MainWindow_Loaded(object sender, RoutedEventArgs e)
    {
        bool admin = IsAdmin();
        AdminBadgeVisibility = admin ? Visibility.Collapsed : Visibility.Visible;
        OnPropertyChanged(nameof(AdminBadgeVisibility));
        UpdateStartupState();

        AppendLog("[ui] NetPick UI ready — folder: " + _appDir);
        if (!File.Exists(EnginePath))
            AppendLog("[ui] WARNING: NetPick.exe is folder me nahi mila. UI engine ke bina kaam nahi karega.");
        if (!admin)
            AppendLog("[ui] Admin nahi ho — kuch apps me inject fail ho sakta hai. Upar 'Run as Admin' dabao.");
        AppendLog("[ui] " + Rules.Count + " rule netpick.ini se load hue.");
        AppendLog("[ui] Guard band hai. 'Start Guard' dabao jab rules ready ho.");
        try
        {
            var others = Process.GetProcessesByName("NetPick").Where(p => p.Id != Environment.ProcessId).ToArray();
            if (others.Length > 0)
                AppendLog("[ui] Note: ek NetPick.exe pehle se chal raha hai (pid " + others[0].Id + "). Double guard se bachne ke liye use band karo.");
        }
        catch { }
    }

    private static bool IsAdmin()
    {
        try
        {
            using var id = System.Security.Principal.WindowsIdentity.GetCurrent();
            var p = new System.Security.Principal.WindowsPrincipal(id);
            return p.IsInRole(System.Security.Principal.WindowsBuiltInRole.Administrator);
        }
        catch { return false; }
    }

    // ================= config =================

    private static string Unquote(string s)
    {
        if (s.Length >= 2 && s[0] == '"' && s[s.Length - 1] == '"') return s.Substring(1, s.Length - 2);
        return s;
    }

    private void LoadConfig()
    {
        _loading = true;
        try
        {
            Rules.Clear();
            if (File.Exists(ConfigPath))
            {
                _lastSavedText = File.ReadAllText(ConfigPath, Encoding.UTF8);
                foreach (var raw in File.ReadAllLines(ConfigPath, Encoding.UTF8))
                {
                    string line = raw.Trim();
                    if (line.Length == 0 || line[0] == ';' || line[0] == '[') continue;
                    bool disabled = false;
                    if (line.StartsWith("#!")) { disabled = true; line = line.Substring(2).Trim(); }
                    else if (line[0] == '#') continue;
                    int eq = line.IndexOf('=');
                    if (eq <= 0) continue;
                    string k = Unquote(line.Substring(0, eq).Trim());
                    string v = Unquote(line.Substring(eq + 1).Trim());
                    if (k.Length == 0 || v.Length == 0) continue;
                    Rules.Add(new RuleItem { Exe = k, Adapter = v, Enabled = !disabled });
                    if (!AdapterChoices.Contains(v)) AdapterChoices.Add(v);
                }
            }
        }
        catch (Exception ex) { AppendLog("[ui] netpick.ini padhne me error: " + ex.Message); }
        finally { _loading = false; }
    }

    private void ScheduleSave()
    {
        if (_loading) return;
        _saveTimer.Stop();
        _saveTimer.Start();
    }

    private void SaveConfig()
    {
        if (_loading) return;
        try
        {
            var sb = new StringBuilder();
            sb.AppendLine("# NetPick rules — NetPickUI dwara manage hota hai");
            sb.AppendLine("# Format: <exe name ya wildcard> = <adapter name / ifIndex / IP>");
            sb.AppendLine("# Line ke shuru me '#!' = rule OFF (disabled).");
            sb.AppendLine();
            int total = 0, enabled = 0;
            foreach (var r in Rules)
            {
                string exe = (r.Exe ?? "").Trim().Replace("\r", "").Replace("\n", "");
                string ad = (r.Adapter ?? "").Trim().Replace("\r", "").Replace("\n", "");
                if (exe.Length == 0 || ad.Length == 0) continue;
                total++;
                if (r.Enabled) enabled++;
                sb.Append(r.Enabled ? "" : "#! ").AppendLine(exe + " = " + ad);
            }
            string text = sb.ToString();
            if (text == _lastSavedText && File.Exists(ConfigPath)) return;
            File.WriteAllText(ConfigPath, text, new UTF8Encoding(false));
            _lastSavedText = text;
            AppendLog("[ui] saved netpick.ini — " + total + " rule(s), " + enabled + " ON");
        }
        catch (Exception ex) { AppendLog("[ui] save error: " + ex.Message); }
    }

    private void Rules_CollectionChanged(object sender, NotifyCollectionChangedEventArgs e)
    {
        if (e.NewItems != null)
            foreach (RuleItem r in e.NewItems) r.PropertyChanged += Rule_PropertyChanged;
        if (e.OldItems != null)
            foreach (RuleItem r in e.OldItems) r.PropertyChanged -= Rule_PropertyChanged;
        ScheduleSave();
    }

    private void Rule_PropertyChanged(object sender, PropertyChangedEventArgs e)
    {
        if (!_loading) ScheduleSave();
    }

    // ================= adapters =================

    private void RefreshAdapters(bool log = true)
    {
        string prev = SelectedAdapter?.Name;
        var list = new List<AdapterInfo>();
        try
        {
            foreach (var ni in NetworkInterface.GetAllNetworkInterfaces())
            {
                if (ni.NetworkInterfaceType == NetworkInterfaceType.Loopback) continue;
                if (ni.Name.Contains("Loopback")) continue;
                var info = new AdapterInfo
                {
                    Name = ni.Name,
                    Description = ni.Description ?? "",
                    IsUp = ni.OperationalStatus == OperationalStatus.Up
                };
                try
                {
                    var props = ni.GetIPProperties();
                    try { info.IfIndex = props.GetIPv4Properties()?.Index ?? 0; } catch { }
                    if (info.IfIndex == 0) { try { info.IfIndex = props.GetIPv6Properties()?.Index ?? 0; } catch { } }
                    foreach (var ua in props.UnicastAddresses)
                    {
                        var addr = ua.Address;
                        if (addr.AddressFamily == AddressFamily.InterNetwork && info.Ip4.Length == 0)
                        {
                            var b = addr.GetAddressBytes();
                            if (b[0] == 169 && b[1] == 254) continue;
                            info.Ip4 = addr.ToString();
                        }
                        else if (addr.AddressFamily == AddressFamily.InterNetworkV6 && info.Ip6.Length == 0)
                        {
                            if (addr.IsIPv6LinkLocal || addr.IsIPv6Multicast || addr.Equals(System.Net.IPAddress.IPv6Loopback)) continue;
                            info.Ip6 = addr.ToString();
                        }
                    }
                }
                catch { }
                list.Add(info);
            }
        }
        catch (Exception ex) { AppendLog("[ui] adapters padhne me error: " + ex.Message); }

        list = list.OrderByDescending(a => a.IsUp).ThenBy(a => a.Name, StringComparer.OrdinalIgnoreCase).ToList();
        Adapters.Clear();
        foreach (var a in list)
        {
            Adapters.Add(a);
            if (!AdapterChoices.Contains(a.Name)) AdapterChoices.Add(a.Name);
        }
        SelectedAdapter = Adapters.FirstOrDefault(a => a.Name == prev)
                          ?? Adapters.FirstOrDefault(a => a.IsUp)
                          ?? Adapters.FirstOrDefault();
        NotifyTestState();
        if (log) AppendLog("[ui] " + Adapters.Count + " adapter mile (" + Adapters.Count(a => a.IsUp) + " up).");
    }

    private void Refresh_Click(object sender, RoutedEventArgs e) => RefreshAdapters();

    // ================= rules UI =================

    private void AddRule_Click(object sender, RoutedEventArgs e)
    {
        string def = SelectedAdapter?.Name ?? AdapterChoices.FirstOrDefault() ?? "";
        if (string.IsNullOrEmpty(def))
        {
            AppendLog("[ui] koi adapter nahi mila — pehle Refresh dabao.");
            return;
        }
        Rules.Add(new RuleItem { Exe = "", Adapter = def, Enabled = true });
    }

    private void DeleteRule_Click(object sender, RoutedEventArgs e)
    {
        if ((sender as FrameworkElement)?.Tag is RuleItem r)
        {
            string label = string.IsNullOrWhiteSpace(r.Exe) ? "(khaali rule)" : r.Exe;
            Rules.Remove(r);
            AppendLog("[ui] rule hataya: " + label);
        }
    }

    private void BrowseExe_Click(object sender, RoutedEventArgs e)
    {
        if ((sender as FrameworkElement)?.Tag is not RuleItem r) return;
        var dlg = new Microsoft.Win32.OpenFileDialog
        {
            Title = "Exe chuno",
            Filter = "Programs (*.exe)|*.exe|All files (*.*)|*.*",
            CheckFileExists = true
        };
        if (dlg.ShowDialog(this) == true) r.Exe = Path.GetFileName(dlg.FileName);
    }

    // ================= self-test =================

    private void NotifyTestState() => OnPropertyChanged(nameof(CanTest));

    private async void SelfTest_Click(object sender, RoutedEventArgs e)
    {
        var ad = SelectedAdapter;
        if (ad == null) { AppendLog("[ui] pehle left list me se adapter chuno."); return; }
        if (!File.Exists(EnginePath)) { AppendLog("[ui] NetPick.exe nahi mila: " + EnginePath); return; }
        if (string.IsNullOrEmpty(ad.Ip4)) { AppendLog("[ui] '" + ad.Name + "' pe IPv4 nahi hai — self-test nahi ho sakta."); return; }

        _testing = true;
        NotifyTestState();
        try
        {
            AppendLog("[ui] self-test: " + ad.Name + " (" + ad.Ip4 + ") → 1.1.1.1:80");
            if (File.Exists(Probe64))
            {
                var lines = await RunCaptureAsync(EnginePath,
                    "run \"" + ad.Name + "\" -- \"" + Probe64 + "\" " + ad.Ip4 + " 1.1.1.1 80", "[test64]");
                AppendLog(lines.Any(l => l.Contains("ALL PASS"))
                    ? "[ui] probe64: PASS"
                    : "[ui] probe64: FAIL ya adhoora — upar output dekho.");
            }
            else AppendLog("[ui] probe64.exe nahi mila — skip.");

            if (File.Exists(Probe32))
            {
                var lines = await RunCaptureAsync(EnginePath,
                    "run \"" + ad.Name + "\" -- \"" + Probe32 + "\" " + ad.Ip4 + " 1.1.1.1 80", "[test32]");
                AppendLog(lines.Any(l => l.Contains("ALL PASS"))
                    ? "[ui] probe32 (WOW64): PASS"
                    : "[ui] probe32 (WOW64): FAIL ya adhoora — upar output dekho.");
            }
            else AppendLog("[ui] probe32.exe nahi mila — skip.");

            AppendLog("[ui] self-test khatam.");
        }
        finally
        {
            _testing = false;
            NotifyTestState();
        }
    }

    private async Task<List<string>> RunCaptureAsync(string exe, string args, string prefix)
    {
        var lines = new List<string>();
        try
        {
            var psi = new ProcessStartInfo(exe, args)
            {
                UseShellExecute = false,
                CreateNoWindow = true,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                StandardOutputEncoding = Encoding.UTF8,
                StandardErrorEncoding = Encoding.UTF8,
                WorkingDirectory = _appDir
            };
            using var p = new Process { StartInfo = psi, EnableRaisingEvents = true };
            p.OutputDataReceived += (s, ev) =>
            {
                if (ev.Data == null) return;
                lock (lines) lines.Add(ev.Data);
                Dispatcher.BeginInvoke(new Action(() => AppendLog(prefix + " " + ev.Data)));
            };
            p.ErrorDataReceived += (s, ev) =>
            {
                if (ev.Data == null) return;
                Dispatcher.BeginInvoke(new Action(() => AppendLog(prefix + "! " + ev.Data)));
            };
            p.Start();
            p.BeginOutputReadLine();
            p.BeginErrorReadLine();
            await Task.Run(() => p.WaitForExit());
        }
        catch (Exception ex) { AppendLog("[ui] run error: " + ex.Message); }
        return lines;
    }

    // ================= guard =================

    private void StartGuard_Click(object sender, RoutedEventArgs e) => StartGuard();
    private void StopGuard_Click(object sender, RoutedEventArgs e) => StopGuard();

    private void StartGuard()
    {
        if (_guard != null && !_guard.HasExited) return;
        if (!File.Exists(EnginePath))
        {
            AppendLog("[ui] NetPick.exe nahi mila: " + EnginePath);
            return;
        }
        try
        {
            var psi = new ProcessStartInfo(EnginePath, "guard --config \"" + ConfigPath + "\"")
            {
                UseShellExecute = false,
                CreateNoWindow = true,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                StandardOutputEncoding = Encoding.UTF8,
                StandardErrorEncoding = Encoding.UTF8,
                WorkingDirectory = _appDir
            };
            var p = new Process { StartInfo = psi, EnableRaisingEvents = true };
            _stoppingGuard = false;
            p.OutputDataReceived += (s, ev) =>
            {
                if (ev.Data != null) Dispatcher.BeginInvoke(new Action(() => AppendLog("[guard] " + ev.Data)));
            };
            p.ErrorDataReceived += (s, ev) =>
            {
                if (ev.Data != null) Dispatcher.BeginInvoke(new Action(() => AppendLog("[guard!] " + ev.Data)));
            };
            p.Exited += (s, ev) => Dispatcher.BeginInvoke(new Action(() =>
            {
                bool wasStopping = _stoppingGuard;
                int code = -1;
                try { code = p.ExitCode; } catch { }
                if (ReferenceEquals(_guard, p))
                {
                    _guard = null;
                    SetGuardUi(false, 0);
                }
                AppendLog(wasStopping
                    ? "[ui] guard band kiya."
                    : "[ui] guard khud band ho gaya (exit " + code + ").");
            }));
            p.Start();
            p.BeginOutputReadLine();
            p.BeginErrorReadLine();
            _guard = p;
            SetGuardUi(true, p.Id);
            AppendLog("[ui] guard start ho raha hai…");
        }
        catch (Exception ex) { AppendLog("[ui] guard start error: " + ex.Message); }
    }

    private void StopGuard()
    {
        var p = _guard;
        if (p == null) return;
        try
        {
            if (!p.HasExited)
            {
                _stoppingGuard = true;
                p.Kill();
            }
        }
        catch (Exception ex) { AppendLog("[ui] guard stop error: " + ex.Message); }
    }

    private void SetGuardUi(bool running, int pid)
    {
        _guardRunning = running;
        GuardStatus = running ? "Guard: chal raha hai (pid " + pid + ")" : "Guard: band";
        try { GuardDot.Fill = (System.Windows.Media.Brush)FindResource(running ? "SuccessBrush" : "MutedBrush"); } catch { }
        OnPropertyChanged(nameof(GuardStatus));
        OnPropertyChanged(nameof(CanStartGuard));
        OnPropertyChanged(nameof(CanStopGuard));
        UpdateTrayMenu();
    }

    // ================= startup =================

    private void UpdateStartupState()
    {
        StartupLabel = File.Exists(StartupCmdPath) ? "Startup: ON" : "Startup: OFF";
        OnPropertyChanged(nameof(StartupLabel));
    }

    private async void Startup_Click(object sender, RoutedEventArgs e)
    {
        if (!File.Exists(EnginePath)) { AppendLog("[ui] NetPick.exe nahi mila."); return; }
        bool on = File.Exists(StartupCmdPath);
        await RunCaptureAsync(EnginePath, on ? "uninstall-startup" : "install-startup", "[startup]");
        UpdateStartupState();
        AppendLog(File.Exists(StartupCmdPath)
            ? "[ui] Startup ON — Windows login pe guard khud chalega."
            : "[ui] Startup OFF.");
    }

    // ================= admin =================

    private void Admin_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            var exe = Environment.ProcessPath;
            if (string.IsNullOrEmpty(exe)) { AppendLog("[ui] process path nahi mila."); return; }
            Process.Start(new ProcessStartInfo(exe) { UseShellExecute = true, Verb = "runas" });
            _exiting = true;
            try { if (_guard != null && !_guard.HasExited) { _stoppingGuard = true; _guard.Kill(); } } catch { }
            Close();
        }
        catch (Exception ex) { AppendLog("[ui] admin relaunch nahi hua: " + ex.Message); }
    }

    // ================= tray =================

    private void InitTray()
    {
        try
        {
            var icon = Drawing.Icon.ExtractAssociatedIcon(Environment.ProcessPath ?? EnginePath);
            _tray = new WinForms.NotifyIcon
            {
                Icon = icon ?? Drawing.SystemIcons.Application,
                Text = "NetPick",
                Visible = true
            };
            var menu = new WinForms.ContextMenuStrip();
            var open = new WinForms.ToolStripMenuItem("NetPick kholo");
            open.Font = new Drawing.Font(open.Font, Drawing.FontStyle.Bold);
            open.Click += (s, e) => Dispatcher.BeginInvoke(new Action(ShowFromTray));
            _trayStart = new WinForms.ToolStripMenuItem("Start Guard");
            _trayStart.Click += (s, e) => Dispatcher.BeginInvoke(new Action(StartGuard));
            _trayStop = new WinForms.ToolStripMenuItem("Stop Guard");
            _trayStop.Click += (s, e) => Dispatcher.BeginInvoke(new Action(StopGuard));
            var exit = new WinForms.ToolStripMenuItem("Exit");
            exit.Click += (s, e) => Dispatcher.BeginInvoke(new Action(ExitApp));
            menu.Items.Add(open);
            menu.Items.Add(new WinForms.ToolStripSeparator());
            menu.Items.Add(_trayStart);
            menu.Items.Add(_trayStop);
            menu.Items.Add(new WinForms.ToolStripSeparator());
            menu.Items.Add(exit);
            _tray.ContextMenuStrip = menu;
            _tray.DoubleClick += (s, e) => Dispatcher.BeginInvoke(new Action(ShowFromTray));
            UpdateTrayMenu();
        }
        catch (Exception ex) { AppendLog("[ui] tray icon error: " + ex.Message); }
    }

    private void UpdateTrayMenu()
    {
        if (_trayStart != null) _trayStart.Enabled = !_guardRunning;
        if (_trayStop != null) _trayStop.Enabled = _guardRunning;
    }

    private void ShowFromTray()
    {
        Show();
        if (WindowState == WindowState.Minimized) WindowState = WindowState.Normal;
        Activate();
        Topmost = true;
        Topmost = false;
        Focus();
    }

    private void ExitApp()
    {
        _exiting = true;
        try { if (_guard != null && !_guard.HasExited) { _stoppingGuard = true; _guard.Kill(); } } catch { }
        Close();
    }

    // ================= window chrome =================

    private void TitleBar_MouseLeftButtonDown(object sender, MouseButtonEventArgs e)
    {
        if (e.ClickCount == 2) { ToggleMaximize(); return; }
        if (e.ButtonState == MouseButtonState.Pressed) { try { DragMove(); } catch { } }
    }

    private void Min_Click(object sender, RoutedEventArgs e) => WindowState = WindowState.Minimized;
    private void Max_Click(object sender, RoutedEventArgs e) => ToggleMaximize();
    private void Close_Click(object sender, RoutedEventArgs e) => Close();

    private void ToggleMaximize()
    {
        WindowState = WindowState == WindowState.Maximized ? WindowState.Normal : WindowState.Maximized;
    }

    protected override void OnClosing(CancelEventArgs e)
    {
        if (_saveTimer != null && _saveTimer.IsEnabled)
        {
            _saveTimer.Stop();
            SaveConfig();
        }
        if (!_exiting && _guard != null && !_guard.HasExited)
        {
            e.Cancel = true;
            Hide();
            try
            {
                _tray?.ShowBalloonTip(1800, "NetPick",
                    "NetPick tray me chala gaya — guard ON hai. Exit ke liye tray icon pe right-click karo.",
                    WinForms.ToolTipIcon.Info);
            }
            catch { }
            return;
        }
        base.OnClosing(e);
    }

    protected override void OnClosed(EventArgs e)
    {
        try
        {
            if (_tray != null) { _tray.Visible = false; _tray.Dispose(); _tray = null; }
        }
        catch { }
        base.OnClosed(e);
    }

    // ================= log + notify =================

    private void ClearLog_Click(object sender, RoutedEventArgs e) => LogBox.Clear();

    private void AppendLog(string line)
    {
        if (!Dispatcher.CheckAccess())
        {
            Dispatcher.BeginInvoke(new Action(() => AppendLog(line)));
            return;
        }
        try
        {
            if (LogBox.Text.Length > 150000)
            {
                string t = LogBox.Text;
                int cut = t.IndexOf('\n', Math.Max(0, t.Length - 80000));
                LogBox.Text = cut >= 0 ? t.Substring(cut + 1) : "";
            }
            LogBox.AppendText("[" + DateTime.Now.ToString("HH:mm:ss") + "] " + line + Environment.NewLine);
            LogBox.ScrollToEnd();
        }
        catch { }
    }

    public event PropertyChangedEventHandler PropertyChanged;
    private void OnPropertyChanged([CallerMemberName] string name = null)
        => PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));
}
