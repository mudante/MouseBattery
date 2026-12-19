// Tray icon rendering into plain 32-bit ARGB pixel buffers (no GDI+).

#include <windows.h>
#include <shellscalingapi.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

#include "icons.h"

#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shcore.lib")

namespace
{
using Pixels = std::vector<uint32_t>; // size*size, top-down, 0xAARRGGBB

constexpr uint32_t kCharging = 0xFF46A0FF;
constexpr uint32_t kLow = 0xFFEB3C3C;
constexpr uint32_t kMedium = 0xFFF5AA1E;
constexpr uint32_t kGood = 0xFF3CC85A;
constexpr uint32_t kUnknown = 0xFF8C8C8C;

uint32_t LevelColor(const BatteryReading& r)
{
    return r.charging || r.full ? kCharging : r.percent <= 15 ? kLow : r.percent <= 35 ? kMedium : kGood;
}

// ---------- battery style ----------

void RenderBattery(Pixels& px, int size, const BatteryReading* r, bool light)
{
    // Layout is designed on a 16x16 grid and scaled.
    auto P = [size](double v) { return static_cast<int>(std::lround(v * size / 16.0)); };
    auto Fill = [&](int l, int t, int rgt, int b, uint32_t argb) {
        for (int y = (std::max)(t, 0); y < (std::min)(b, size); ++y)
            for (int x = (std::max)(l, 0); x < (std::min)(rgt, size); ++x)
                px[y * size + x] = argb;
    };

    // Only the outer edges are scaled. The outline and the gap before the fill are one width,
    // applied to every side, so the icon stays symmetric at any size (rounding each edge
    // separately made the left gap wider than the right one at 125 % scaling).
    const int unit = (std::max)(1, P(1));
    const int top = P(3), bottom = P(13), bodyRight = P(14);
    int nubHeight = P(4);
    if ((bottom - top - nubHeight) % 2) ++nubHeight; // same parity as the body, so it's centred
    const int nubTop = top + (bottom - top - nubHeight) / 2;

    const uint32_t outline = !r ? kUnknown : light ? 0xFF1E1E1E : 0xFFFFFFFF;
    Fill(0, top, bodyRight, bottom, outline);                                // body
    Fill(bodyRight, nubTop, size, nubTop + nubHeight, outline);              // nub
    Fill(unit, top + unit, bodyRight - unit, bottom - unit, 0);              // hollow inside

    if (!r) return;

    const int l = 2 * unit, t = top + 2 * unit, rgt = bodyRight - 2 * unit, b = bottom - 2 * unit;
    const int pct = std::clamp(r->percent, 0, 100);
    int w = static_cast<int>(std::lround((rgt - l) * pct / 100.0));
    if (pct > 0) w = (std::max)(w, 1);
    Fill(l, t, l + w, b, LevelColor(*r));

    if (r->charging)
    {
        // Lightning bolt in the outline colour: a polygon on the 16x16 grid, filled per pixel centre.
        static constexpr double bolt[][2] = {
            {9.2, 4.6}, {4.8, 8.4}, {7.2, 8.4}, {5.8, 11.4}, {10.2, 7.4}, {7.8, 7.4},
        };
        const double scale = size / 16.0;
        for (int y = P(5); y < P(11); ++y)
            for (int x = P(2); x < P(12); ++x)
            {
                double gx = (x + 0.5) / scale, gy = (y + 0.5) / scale;
                bool inside = false;
                for (size_t i = 0, j = std::size(bolt) - 1; i < std::size(bolt); j = i++)
                {
                    double xi = bolt[i][0], yi = bolt[i][1], xj = bolt[j][0], yj = bolt[j][1];
                    if ((yi > gy) != (yj > gy) && gx < (xj - xi) * (gy - yi) / (yj - yi) + xi) inside = !inside;
                }
                if (inside) px[y * size + x] = outline;
            }
    }
}

// ---------- number style ----------

bool InsideRoundedSquare(int x, int y, int size, double radius)
{
    double cx = x + 0.5, cy = y + 0.5;
    double dx = (std::max)({radius - cx, cx - (size - radius), 0.0});
    double dy = (std::max)({radius - cy, cy - (size - radius), 0.0});
    return dx * dx + dy * dy <= radius * radius;
}

void RenderNumber(Pixels& px, int size, const BatteryReading* r)
{
    const uint32_t bg = r ? LevelColor(*r) : 0xFF6E6E6E;
    const std::wstring label = !r ? L"–" : r->percent >= 100 ? L"F" : std::to_wstring(r->percent);

    // Render the text white-on-black with GDI, then use its brightness as coverage.
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), size, -size, 1, 32, BI_RGB};
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dc || !bmp) { if (dc) DeleteDC(dc); return; }
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    std::fill_n(static_cast<uint32_t*>(bits), size * size, 0u);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));

    // Largest bold font whose text still fits with a 1px margin.
    HFONT font = nullptr;
    for (int h = size + size / 4; h >= 6; --h)
    {
        HFONT f = CreateFontW(-h, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                              CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        HGDIOBJ prev = SelectObject(dc, f);
        SIZE ext{};
        TEXTMETRICW tm{};
        GetTextExtentPoint32W(dc, label.c_str(), static_cast<int>(label.size()), &ext);
        GetTextMetricsW(dc, &tm);
        SelectObject(dc, prev);
        // Digits occupy roughly ascent minus internal leading vertically.
        if (ext.cx <= size - 2 && tm.tmAscent - tm.tmInternalLeading <= size - 4) { font = f; break; }
        DeleteObject(f);
    }
    if (font)
    {
        HGDIOBJ prev = SelectObject(dc, font);
        TEXTMETRICW tm{};
        GetTextMetricsW(dc, &tm);
        // Center the digit body (cap height), not the whole cell.
        int capTop = tm.tmInternalLeading;
        int capHeight = tm.tmAscent - tm.tmInternalLeading;
        RECT rc{0, (size - capHeight) / 2 - capTop, size, size * 2};
        DrawTextW(dc, label.c_str(), static_cast<int>(label.size()), &rc, DT_CENTER | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, prev);
        DeleteObject(font);
    }
    GdiFlush();

    const auto* text = static_cast<const uint32_t*>(bits);
    const double radius = size * 0.2;
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
        {
            if (!InsideRoundedSquare(x, y, size, radius)) { px[y * size + x] = 0; continue; }
            double a = ((text[y * size + x] >> 8) & 0xFF) / 255.0; // green channel = coverage
            auto mix = [a](uint32_t c, int shift) {
                double v = ((c >> shift) & 0xFF) * (1 - a) + 255 * a;
                return static_cast<uint32_t>(std::lround(v)) << shift;
            };
            px[y * size + x] = 0xFF000000 | mix(bg, 16) | mix(bg, 8) | mix(bg, 0);
        }

    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
}

Pixels Render(const BatteryReading* r, settings::IconStyle style, bool light, int size)
{
    Pixels px(static_cast<size_t>(size) * size, 0u);
    if (style == settings::IconStyle::Number) RenderNumber(px, size, r);
    else RenderBattery(px, size, r, light);
    return px;
}
} // namespace

// The tray is on the primary monitor's taskbar. GetSystemMetrics() keeps the scaling from
// sign-in, so after changing it in Settings the icon would be drawn at the old size and stretched
// by Windows (blurry). Ask for the primary monitor's current scaling instead.
int TrayIconSize()
{
    UINT dpiX = 0, dpiY = 0;
    HMONITOR primary = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    if (FAILED(GetDpiForMonitor(primary, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)) || dpiX == 0) dpiX = GetDpiForSystem();
    return (std::max)(16, GetSystemMetricsForDpi(SM_CXSMICON, dpiX));
}

bool TaskbarIsLight()
{
    DWORD v = 0, size = sizeof(v);
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS &&
           v == 1;
}

HICON MakeTrayIcon(const BatteryReading* r, settings::IconStyle style, bool lightTaskbar, int size)
{
    Pixels px = Render(r, style, lightTaskbar, size);

    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), size, -size, 1, 32, BI_RGB};
    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!color) return nullptr;
    std::copy(px.begin(), px.end(), static_cast<uint32_t*>(bits));

    // All-zero AND mask; transparency comes from the alpha channel.
    std::vector<BYTE> zeros(((size + 15) / 16) * 2 * size, 0);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, zeros.data());

    ICONINFO ii{TRUE, 0, 0, mask, color};
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(mask);
    DeleteObject(color);
    return icon;
}

bool WriteIconPreview(const std::wstring& path, int size)
{
    std::vector<std::optional<BatteryReading>> samples;
    for (int p : {100, 80, 55, 30, 15, 3}) samples.push_back(BatteryReading{L"", p, false, false, false, 0});
    samples.push_back(BatteryReading{L"", 60, true, false, false, 0});  // charging
    samples.push_back(BatteryReading{L"", 10, true, false, false, 0});  // charging, low
    samples.push_back(BatteryReading{L"", 100, false, true, false, 0}); // full on cable
    samples.push_back(std::nullopt);                                    // not found

    struct Row { settings::IconStyle style; bool light; uint32_t bg; };
    const Row rows[] = {
        {settings::IconStyle::Battery, false, 0xFF202020},
        {settings::IconStyle::Battery, true, 0xFFF3F3F3},
        {settings::IconStyle::Number, false, 0xFF202020},
        {settings::IconStyle::Number, true, 0xFFF3F3F3},
    };

    const int zoom = 8, pad = 8, cell = size * zoom + pad;
    const int width = cell * static_cast<int>(samples.size()) + pad;
    const int height = cell * static_cast<int>(std::size(rows)) + pad;
    std::vector<uint32_t> sheet(static_cast<size_t>(width) * height, 0xFF000000);

    for (size_t ri = 0; ri < std::size(rows); ++ri)
    {
        const Row& row = rows[ri];
        for (int y = 0; y < cell; ++y)
            for (int x = 0; x < width; ++x)
                sheet[(ri * cell + y) * width + x] = row.bg;

        for (size_t si = 0; si < samples.size(); ++si)
        {
            const BatteryReading* r = samples[si] ? &*samples[si] : nullptr;
            Pixels px = Render(r, row.style, row.light, size);
            for (int y = 0; y < size * zoom; ++y)
                for (int x = 0; x < size * zoom; ++x)
                {
                    uint32_t c = px[(y / zoom) * size + (x / zoom)];
                    double a = (c >> 24) / 255.0;
                    uint32_t bg = row.bg, out = 0xFF000000;
                    for (int s : {16, 8, 0})
                        out |= static_cast<uint32_t>(std::lround(((c >> s) & 0xFF) * a + ((bg >> s) & 0xFF) * (1 - a))) << s;
                    sheet[(ri * cell + pad + y) * width + pad + si * cell + x] = out;
                }
        }
    }

    // 32-bit top-down BMP.
    BITMAPFILEHEADER fh{};
    BITMAPINFOHEADER ih{sizeof(ih), width, -height, 1, 32, BI_RGB};
    DWORD pixelBytes = static_cast<DWORD>(sheet.size() * 4);
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + pixelBytes;

    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD w;
    bool ok = WriteFile(f, &fh, sizeof(fh), &w, nullptr) && WriteFile(f, &ih, sizeof(ih), &w, nullptr) &&
              WriteFile(f, sheet.data(), pixelBytes, &w, nullptr);
    CloseHandle(f);
    return ok;
}
