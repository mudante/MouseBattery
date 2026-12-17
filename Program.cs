using System.Drawing.Drawing2D;
using System.Drawing.Text;
using System.Runtime.InteropServices;
using HidSharp;
using Microsoft.Win32;

namespace MouseBattery;

static class Program
{
    [STAThread]
    static void Main(string[] args)
    {
        if (args.Contains("--probe"))
        {
            // Diagnostic mode: write what we find to probe.log next to the exe and exit.
            var log = new List<string>();
            Hidpp.Log = log.Add;
            var r = Hidpp.ReadBattery(receiversOnly: args.Contains("--receiver"));
            log.Add(r is null ? "RESULT: no reading" : $"RESULT: {r}");
            File.WriteAllLines(Path.Combine(AppContext.BaseDirectory, "probe.log"), log);
            return;
        }

        if (args.Length == 2 && args[0] == "--make-ico")
        {
            // Writes the app icon (multi-size .ico with PNG frames) used as ApplicationIcon.
            AppIcon.Write(args[1]);
            return;
        }

        if (args.Contains("--preview"))
        {
            // Renders sample icons, enlarged 8x, to preview.png next to the exe.
            int[] levels = [100, 80, 55, 30, 10, 3];
            var samples = levels.Select(p => new BatteryReading("x", p, false, false, false, null))
                .Append(new BatteryReading("x", 60, true, false, false, null))
                .Append(null).ToList();
            const int zoom = 8, cell = 16 * zoom + 8;
            using var sheet = new Bitmap(cell * samples.Count, cell);
            using (var g = Graphics.FromImage(sheet))
            {
                g.Clear(Color.FromArgb(32, 32, 32));
                g.InterpolationMode = InterpolationMode.NearestNeighbor;
                g.PixelOffsetMode = PixelOffsetMode.Half;
                for (int i = 0; i < samples.Count; i++)
                {
                    using var ico = TrayContext.DrawIcon(samples[i]);
                    using var bmp = ico.ToBitmap();
                    g.DrawImage(bmp, i * cell + 4, 4, 16 * zoom, 16 * zoom);
                }
            }
            sheet.Save(Path.Combine(AppContext.BaseDirectory, "preview.png"));
            return;
        }

        using var mutex = new Mutex(true, "MouseBatteryTray-single-instance", out bool first);
        if (!first) return;

        ApplicationConfiguration.Initialize();
        Application.Run(new TrayContext());
    }
}

sealed class TrayContext : ApplicationContext
{
    static readonly TimeSpan PollInterval = TimeSpan.FromSeconds(60);
    const string RunKey = @"Software\Microsoft\Windows\CurrentVersion\Run";
    const string RunValue = "MouseBattery";

    readonly NotifyIcon _tray = new();
    readonly System.Windows.Forms.Timer _timer = new();
    readonly ToolStripMenuItem _statusItem = new() { Enabled = false };
    readonly ToolStripMenuItem _autostartItem = new("Start with Windows");
    readonly SynchronizationContext _ui;

    BatteryReading? _last;
    DateTime _lastSeen;
    bool _refreshing;
    Icon? _currentIcon;

    public TrayContext()
    {
        _ui = SynchronizationContext.Current ?? new WindowsFormsSynchronizationContext();

        _autostartItem.Checked = IsAutostartEnabled();
        _autostartItem.Click += (_, _) => ToggleAutostart();

        var menu = new ContextMenuStrip();
        menu.Items.Add(_statusItem);
        menu.Items.Add(new ToolStripSeparator());
        menu.Items.Add("Refresh now", null, (_, _) => Refresh());
        menu.Items.Add(_autostartItem);
        menu.Items.Add(new ToolStripSeparator());
        menu.Items.Add("Quit", null, (_, _) => ExitThread());

        _tray.ContextMenuStrip = menu;
        _tray.MouseClick += (_, e) => { if (e.Button == MouseButtons.Left) Refresh(); };
        SetDisplay(null, "Looking for mouse…");
        _tray.Visible = true;

        _timer.Interval = (int)PollInterval.TotalMilliseconds;
        _timer.Tick += (_, _) => Refresh();
        _timer.Start();

        // Re-check soon after the receiver/cable is plugged in or removed.
        DeviceList.Local.Changed += (_, _) =>
            _ui.Post(_ => { _timer.Stop(); _timer.Interval = 3000; _timer.Start(); }, null);

        // Light/dark taskbar switch: redraw so the outline stays visible.
        SystemEvents.UserPreferenceChanged += OnThemeChanged;

        Refresh();
    }

    void Refresh()
    {
        if (_refreshing) return;
        _refreshing = true;
        _timer.Interval = (int)PollInterval.TotalMilliseconds;

        Task.Run(() =>
        {
            BatteryReading? r = null;
            try { r = Hidpp.ReadBattery(); } catch { /* treat as unavailable */ }
            _ui.Post(_ => OnReading(r), null);
        });
    }

    void OnReading(BatteryReading? r)
    {
        _refreshing = false;
        if (r != null)
        {
            _last = r;
            _lastSeen = DateTime.Now;
            string state = r.Full ? " (fully charged)" : r.Charging ? " (charging)" : "";
            string approx = r.Estimated ? "~" : "";
            SetDisplay(r, $"{r.DeviceName}: {approx}{r.Percent}%{state}");
        }
        else if (_last != null)
        {
            SetDisplay(null, $"{_last.DeviceName}: asleep or disconnected\nLast: {_last.Percent}% at {_lastSeen:HH:mm}");
        }
        else
        {
            SetDisplay(null, "Mouse not found (asleep, off, or no receiver)");
        }
    }

    BatteryReading? _shown;
    string _shownText = "";

    void OnThemeChanged(object? sender, UserPreferenceChangedEventArgs e) =>
        _ui.Post(_ => SetDisplay(_shown, _shownText), null);

    void SetDisplay(BatteryReading? r, string text)
    {
        _shown = r;
        _shownText = text;
        _statusItem.Text = text.Replace("\n", " · ");
        _tray.Text = text.Length > 127 ? text[..127] : text;

        var old = _currentIcon;
        _currentIcon = DrawIcon(r);
        _tray.Icon = _currentIcon;
        old?.Dispose();
    }

    internal static Icon DrawIcon(BatteryReading? r)
    {
        int size = Math.Max(16, SystemInformation.SmallIconSize.Width);
        using var bmp = new Bitmap(size, size);
        using (var g = Graphics.FromImage(bmp))
        {
            // Pixel-aligned drawing so the battery stays crisp at 16x16.
            g.SmoothingMode = SmoothingMode.None;
            g.Clear(Color.Transparent);

            // Layout is designed on a 16x16 grid and scaled to the actual icon size.
            int P(float v) => (int)Math.Round(v * size / 16f);

            Color outline = r is null ? Color.FromArgb(140, 140, 140)
                : TaskbarIsLight() ? Color.FromArgb(30, 30, 30) : Color.White;

            var body = Rectangle.FromLTRB(0, P(3), P(14), P(13));
            var hollow = Rectangle.FromLTRB(P(1), P(4), P(13), P(12));
            var nub = Rectangle.FromLTRB(P(14), P(6), P(16), P(10));

            using (var brush = new SolidBrush(outline))
            {
                g.FillRectangle(brush, body);
                g.FillRectangle(brush, nub);
            }

            // Punch out the inside of the body so the taskbar shows through.
            g.CompositingMode = CompositingMode.SourceCopy;
            using (var clear = new SolidBrush(Color.Transparent))
                g.FillRectangle(clear, hollow);
            g.CompositingMode = CompositingMode.SourceOver;

            if (r != null)
            {
                Color fill = r.Charging || r.Full ? Color.FromArgb(70, 160, 255)
                    : r.Percent <= 15 ? Color.FromArgb(235, 60, 60)
                    : r.Percent <= 35 ? Color.FromArgb(245, 170, 30)
                    : Color.FromArgb(60, 200, 90);

                var inner = Rectangle.FromLTRB(P(2), P(5), P(12), P(11));
                int width = (int)Math.Round(inner.Width * Math.Clamp(r.Percent, 0, 100) / 100.0);
                if (r.Percent > 0) width = Math.Max(width, 1);
                using var brush = new SolidBrush(fill);
                g.FillRectangle(brush, inner.X, inner.Y, width, inner.Height);
            }
        }

        IntPtr h = bmp.GetHicon();
        try { return (Icon)Icon.FromHandle(h).Clone(); }
        finally { DestroyIcon(h); }
    }

    static bool TaskbarIsLight()
    {
        using var key = Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\Windows\CurrentVersion\Themes\Personalize");
        return key?.GetValue("SystemUsesLightTheme") is int v && v == 1;
    }

    static bool IsAutostartEnabled()
    {
        using var key = Registry.CurrentUser.OpenSubKey(RunKey);
        return key?.GetValue(RunValue) is string;
    }

    void ToggleAutostart()
    {
        using var key = Registry.CurrentUser.CreateSubKey(RunKey);
        if (IsAutostartEnabled())
            key.DeleteValue(RunValue, false);
        else
            key.SetValue(RunValue, $"\"{Environment.ProcessPath}\"");
        _autostartItem.Checked = IsAutostartEnabled();
    }

    protected override void ExitThreadCore()
    {
        _timer.Stop();
        SystemEvents.UserPreferenceChanged -= OnThemeChanged;
        _tray.Visible = false;
        _tray.Dispose();
        _currentIcon?.Dispose();
        base.ExitThreadCore();
    }

    [DllImport("user32.dll")]
    static extern bool DestroyIcon(IntPtr hIcon);
}
