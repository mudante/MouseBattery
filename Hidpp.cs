using System.Text;
using HidSharp;

namespace MouseBattery;

public sealed record BatteryReading(
    string DeviceName,
    int Percent,
    bool Charging,
    bool Full,
    bool Estimated,        // true when derived from voltage
    int? VoltageMv);

/// <summary>
/// Minimal Logitech HID++ 2.0 client: finds a Logitech device (Lightspeed receiver or
/// a wired mouse) and reads its battery. Only uses the 20-byte "long" HID++ collection.
/// </summary>
public static class Hidpp
{
    const int LogitechVid = 0x046D;
    const byte ReportLong = 0x11;
    const byte SwId = 0x0A;          // arbitrary non-zero software id, echoed back in replies
    const byte WiredIndex = 0xFF;

    const ushort FeatRoot = 0x0000;
    const ushort FeatDeviceName = 0x0005;
    const ushort FeatBatteryStatus = 0x1000;
    const ushort FeatBatteryVoltage = 0x1001;
    const ushort FeatUnifiedBattery = 0x1004;

    // Known Logitech receivers (Unifying / Lightspeed / Bolt). Anything else from Logitech
    // that exposes the HID++ long collection is treated as a directly-connected device.
    static readonly HashSet<int> ReceiverPids =
    [
        0xC52B, 0xC532, 0xC534, 0xC539, 0xC53A, 0xC53D, 0xC53F,
        0xC541, 0xC545, 0xC547, 0xC548, 0xC54D,
    ];

    static readonly HashSet<int> LightspeedPids = [0xC539, 0xC53A, 0xC53D, 0xC53F, 0xC541, 0xC545, 0xC547, 0xC54D];

    public static Action<string>? Log;

    /// <summary>Returns the first battery reading it can get, or null if no device answered.</summary>
    public static BatteryReading? ReadBattery(bool receiversOnly = false)
    {
        var candidates = DeviceList.Local.GetHidDevices(LogitechVid)
            .Where(IsLongHidppCollection)
            .Where(d => !receiversOnly || ReceiverPids.Contains(d.ProductID))
            // Prefer a cable connection (mouse plugged in): it's usually what's live while charging.
            .OrderBy(d => ReceiverPids.Contains(d.ProductID) ? 1 : 0)
            .ToList();

        Log?.Invoke($"Found {candidates.Count} HID++ interface(s)");

        foreach (var dev in candidates)
        {
            bool isReceiver = ReceiverPids.Contains(dev.ProductID);
            Log?.Invoke($"  PID {dev.ProductID:X4} ({(isReceiver ? "receiver" : "direct")}) {dev.DevicePath}");

            if (!dev.TryOpen(out HidStream? stream)) { Log?.Invoke("    could not open"); continue; }
            using (stream)
            {
                byte[] indices = !isReceiver ? [WiredIndex]
                    : LightspeedPids.Contains(dev.ProductID) ? [1]   // single-device receiver
                    : [1, 2, 3, 4, 5, 6];
                foreach (var idx in indices)
                {
                    try
                    {
                        var reading = ReadFrom(stream, idx);
                        if (reading != null) return reading;
                    }
                    catch (Exception ex)
                    {
                        Log?.Invoke($"    index {idx}: {ex.Message}");
                    }
                }
            }
        }
        return null;
    }

    static bool IsLongHidppCollection(HidDevice d)
    {
        try { return d.GetMaxOutputReportLength() == 20 && d.GetMaxInputReportLength() == 20; }
        catch { return false; }
    }

    static BatteryReading? ReadFrom(HidStream s, byte dev)
    {
        string name = TryGetName(s, dev) ?? "Logitech mouse";

        byte unified = GetFeatureIndex(s, dev, FeatUnifiedBattery);
        if (unified != 0)
        {
            var r = Request(s, dev, unified, 1); // get_status
            int status = r[2];
            return new BatteryReading(name, r[0], status is 1 or 2, status == 3, false, null);
        }

        byte status1000 = GetFeatureIndex(s, dev, FeatBatteryStatus);
        if (status1000 != 0)
        {
            var r = Request(s, dev, status1000, 0); // GetBatteryLevelStatus
            int st = r[2];
            return new BatteryReading(name, r[0], st is 1 or 2 or 4, st == 3, false, null);
        }

        byte voltage = GetFeatureIndex(s, dev, FeatBatteryVoltage);
        if (voltage != 0)
        {
            var r = Request(s, dev, voltage, 0); // GetBatteryInfo
            int mv = (r[0] << 8) | r[1];
            byte flags = r[2];
            bool charging = (flags & 0x80) != 0;
            bool full = charging && (flags & 0x07) == 1;
            return new BatteryReading(name, VoltageToPercent(mv), charging && !full, full, true, mv);
        }

        Log?.Invoke($"    index {dev}: no battery feature");
        return null;
    }

    static string? TryGetName(HidStream s, byte dev)
    {
        try
        {
            byte idx = GetFeatureIndex(s, dev, FeatDeviceName);
            if (idx == 0) return null;
            int len = Request(s, dev, idx, 0)[0];
            var sb = new StringBuilder();
            while (sb.Length < len)
            {
                var chunk = Request(s, dev, idx, 1, (byte)sb.Length);
                foreach (var b in chunk)
                {
                    if (b == 0 || sb.Length >= len) break;
                    sb.Append((char)b);
                }
                if (chunk[0] == 0) break;
            }
            return sb.Length > 0 ? sb.ToString() : null;
        }
        catch { return null; }
    }

    static byte GetFeatureIndex(HidStream s, byte dev, ushort feature)
    {
        var r = Request(s, dev, 0, 0, (byte)(feature >> 8), (byte)feature);
        return r[0];
    }

    /// <summary>Sends a long HID++ 2.0 request and returns the 16 payload bytes of the reply.</summary>
    static byte[] Request(HidStream s, byte dev, byte featIdx, byte func, params byte[] args)
    {
        var tx = new byte[20];
        tx[0] = ReportLong;
        tx[1] = dev;
        tx[2] = featIdx;
        tx[3] = (byte)((func << 4) | SwId);
        Array.Copy(args, 0, tx, 4, Math.Min(args.Length, 16));

        s.WriteTimeout = 1000;
        s.Write(tx);

        var rx = new byte[20];
        var deadline = DateTime.UtcNow.AddMilliseconds(1200);
        while (true)
        {
            int remaining = (int)(deadline - DateTime.UtcNow).TotalMilliseconds;
            if (remaining <= 0) throw new TimeoutException("no reply (device asleep or off?)");
            s.ReadTimeout = remaining;

            int n;
            try { n = s.Read(rx, 0, rx.Length); }
            catch (TimeoutException) { throw new TimeoutException("no reply (device asleep or off?)"); }

            if (n < 5 || rx[0] != ReportLong || rx[1] != dev) continue; // unrelated notification

            if (rx[2] == 0xFF && rx[3] == featIdx && rx[4] == tx[3])
                throw new IOException($"HID++ error 0x{rx[5]:X2}");

            if (rx[2] == featIdx && rx[3] == tx[3])
                return rx[4..20];
        }
    }

    // Li-Po discharge curve approximation (same points Solaar uses for HID++ voltage devices).
    static readonly (int mv, int pct)[] Curve =
    [
        (4186, 100), (4067, 90), (3989, 80), (3922, 70), (3859, 60), (3811, 50),
        (3778, 40), (3751, 30), (3717, 20), (3671, 10), (3646, 5), (3579, 2), (3500, 0),
    ];

    static int VoltageToPercent(int mv)
    {
        if (mv >= Curve[0].mv) return 100;
        for (int i = 1; i < Curve.Length; i++)
        {
            if (mv >= Curve[i].mv)
            {
                var (hiMv, hiPct) = Curve[i - 1];
                var (loMv, loPct) = Curve[i];
                return loPct + (int)Math.Round((double)(mv - loMv) / (hiMv - loMv) * (hiPct - loPct));
            }
        }
        return 0;
    }
}
