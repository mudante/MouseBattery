using System.Drawing.Drawing2D;
using System.Drawing.Imaging;

namespace MouseBattery;

/// <summary>Generates the program's own icon: a white battery with a green fill on a dark rounded tile.</summary>
static class AppIcon
{
    static readonly int[] Sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256];

    public static void Write(string path)
    {
        var frames = Sizes.Select(s =>
        {
            using var bmp = Render(s);
            // 256px frame as PNG (standard); smaller frames as classic 32-bit DIBs for best compatibility.
            if (s >= 256)
            {
                using var ms = new MemoryStream();
                bmp.Save(ms, ImageFormat.Png);
                return (size: s, png: ms.ToArray());
            }
            return (size: s, png: ToDib(bmp));
        }).ToList();

        using var fs = File.Create(path);
        using var w = new BinaryWriter(fs);
        w.Write((ushort)0);            // reserved
        w.Write((ushort)1);            // type: icon
        w.Write((ushort)frames.Count);

        int offset = 6 + 16 * frames.Count;
        foreach (var (size, png) in frames)
        {
            w.Write((byte)(size >= 256 ? 0 : size));
            w.Write((byte)(size >= 256 ? 0 : size));
            w.Write((byte)0);          // palette
            w.Write((byte)0);          // reserved
            w.Write((ushort)1);        // planes
            w.Write((ushort)32);       // bpp
            w.Write(png.Length);
            w.Write(offset);
            offset += png.Length;
        }
        foreach (var (_, png) in frames) w.Write(png);
    }

    static byte[] ToDib(Bitmap bmp)
    {
        int n = bmp.Width;
        int maskStride = ((n + 31) / 32) * 4;
        using var ms = new MemoryStream();
        using var w = new BinaryWriter(ms);
        // BITMAPINFOHEADER (height is doubled: XOR image + AND mask)
        w.Write(40); w.Write(n); w.Write(n * 2);
        w.Write((ushort)1); w.Write((ushort)32);
        w.Write(0); w.Write(n * n * 4 + maskStride * n);
        w.Write(0); w.Write(0); w.Write(0); w.Write(0);
        // Pixels, bottom-up, BGRA
        for (int y = n - 1; y >= 0; y--)
            for (int x = 0; x < n; x++)
            {
                var c = bmp.GetPixel(x, y);
                w.Write(c.B); w.Write(c.G); w.Write(c.R); w.Write(c.A);
            }
        // AND mask: all zero, transparency comes from alpha
        w.Write(new byte[maskStride * n]);
        return ms.ToArray();
    }

    static Bitmap Render(int size)
    {
        var bmp = new Bitmap(size, size, PixelFormat.Format32bppArgb);
        using var g = Graphics.FromImage(bmp);
        g.Clear(Color.Transparent);
        bool small = size <= 24;
        g.SmoothingMode = small ? SmoothingMode.None : SmoothingMode.AntiAlias;
        g.PixelOffsetMode = PixelOffsetMode.Half;

        float u = size / 16f;   // design grid is 16x16
        RectangleF R(float l, float t, float r, float b) =>
            small ? Rectangle.FromLTRB((int)Math.Round(l * u), (int)Math.Round(t * u), (int)Math.Round(r * u), (int)Math.Round(b * u))
                  : RectangleF.FromLTRB(l * u, t * u, r * u, b * u);

        // Dark rounded tile.
        using (var tile = Rounded(R(0, 0, 16, 16), small ? 0 : 3.2f * u))
        using (var brush = new SolidBrush(Color.FromArgb(38, 42, 48)))
            g.FillPath(brush, tile);

        // Battery: white body + nub, hollow inside, green fill.
        float rad = small ? 0 : 1.1f * u;
        using (var white = new SolidBrush(Color.White))
        {
            using (var body = Rounded(R(1.5f, 4, 13, 12), rad)) g.FillPath(white, body);
            using (var nub = Rounded(R(13, 6.3f, 14.6f, 9.7f), small ? 0 : 0.5f * u)) g.FillPath(white, nub);
        }
        using (var hollow = Rounded(R(2.6f, 5.1f, 11.9f, 10.9f), small ? 0 : 0.5f * u))
        using (var dark = new SolidBrush(Color.FromArgb(38, 42, 48)))
            g.FillPath(dark, hollow);
        using (var fill = Rounded(R(3.6f, 6.1f, 9.4f, 9.9f), small ? 0 : 0.3f * u))
        using (var green = new SolidBrush(Color.FromArgb(60, 200, 90)))
            g.FillPath(green, fill);

        return bmp;
    }

    static GraphicsPath Rounded(RectangleF r, float rad)
    {
        var p = new GraphicsPath();
        if (rad <= 0) { p.AddRectangle(r); return p; }
        float d = rad * 2;
        p.AddArc(r.Left, r.Top, d, d, 180, 90);
        p.AddArc(r.Right - d, r.Top, d, d, 270, 90);
        p.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90);
        p.AddArc(r.Left, r.Bottom - d, d, d, 90, 90);
        p.CloseFigure();
        return p;
    }
}
