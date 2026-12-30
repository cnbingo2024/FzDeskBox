// overlay.cpp —— 盒子绘制层实现
// 分层窗口 SetParent 到 SHELLDLL_DefView，浮在桌面图标之上。
// 盒内图标由本层自己绘制，盒子里的文件真的躺在磁盘目录里。
// 拖文件进盒子走的是系统 OLE 拖放（IDropTarget），和 Coodesker 同机制：
// 拖动过程中系统的拖拽影子永远在最上层，松手当场就知道拖的是哪个文件。
#include "overlay.h"
#include "app.h"
#include <shellapi.h>

using namespace Gdiplus;

// ---------------------------------------------------------------- 小工具
static void AddRoundRect(GraphicsPath& path, const RectF& r, float rad) {
    float d = rad * 2.0f;
    if (d > r.Width)  d = r.Width;
    if (d > r.Height) d = r.Height;
    path.AddArc(r.X, r.Y, d, d, 180.0f, 90.0f);
    path.AddArc(r.GetRight() - d, r.Y, d, d, 270.0f, 90.0f);
    path.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0.0f, 90.0f);
    path.AddArc(r.X, r.GetBottom() - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

// ---------------------------------------------------------------- 毛玻璃底图
// 苹果那种"毛玻璃"本质是：把背后的内容模糊一层，再叠一层白纱 + 高光边。
// 盒子背后就是桌面壁纸，所以这里取当前壁纸 → 缩到 1/4 → 方框模糊 → 按屏幕坐标取样。
// 不用截屏：不会把盒子自己截进去（无反馈），也不会闪；换壁纸会自动重建。
namespace {
struct GlassCache {
    std::wstring     path;
    int              vx = 0, vy = 0, vw = 0, vh = 0;
    Gdiplus::Bitmap* small = nullptr;     // 已模糊的小图（1/kGlassDown 尺寸）
};
GlassCache g_glass;
const int kGlassDown   = 4;    // 缩小倍数
const int kBlurRadius  = 5;    // 小图上的模糊半径（≈ 屏幕上 20px）

void GlassFree() {
    if (g_glass.small) { delete g_glass.small; g_glass.small = nullptr; }
    g_glass.path.clear();
}

// 三通道可分离方框模糊（原地），alpha 不参与
void BoxBlur(BYTE* data, int w, int h, int stride, int r) {
    if (r < 1 || w < 1 || h < 1) return;
    std::vector<BYTE> tmp((size_t)stride * h);
    for (int y = 0; y < h; ++y) {
        BYTE* row = data + (size_t)y * stride;
        for (int c = 0; c < 3; ++c) {
            int sum = 0, cnt = 0;
            for (int x = -r; x <= r; ++x) {
                int xx = x < 0 ? 0 : (x >= w ? w - 1 : x);
                sum += row[xx * 4 + c]; ++cnt;
            }
            for (int x = 0; x < w; ++x) {
                tmp[(size_t)y * stride + x * 4 + c] = (BYTE)(sum / cnt);
                int xo = x - r, xi = x + r + 1;
                xo = xo < 0 ? 0 : (xo >= w ? w - 1 : xo);
                xi = xi < 0 ? 0 : (xi >= w ? w - 1 : xi);
                sum += row[xi * 4 + c] - row[xo * 4 + c];
            }
        }
        for (int x = 0; x < w; ++x) tmp[(size_t)y * stride + x * 4 + 3] = 255;
    }
    memcpy(data, tmp.data(), (size_t)stride * h);

    for (int x = 0; x < w; ++x) {
        for (int c = 0; c < 3; ++c) {
            int sum = 0, cnt = 0;
            for (int y = -r; y <= r; ++y) {
                int yy = y < 0 ? 0 : (y >= h ? h - 1 : y);
                sum += data[(size_t)yy * stride + x * 4 + c]; ++cnt;
            }
            for (int y = 0; y < h; ++y) {
                tmp[(size_t)y * stride + x * 4 + c] = (BYTE)(sum / cnt);
                int yo = y - r, yi = y + r + 1;
                yo = yo < 0 ? 0 : (yo >= h ? h - 1 : yo);
                yi = yi < 0 ? 0 : (yi >= h ? h - 1 : yi);
                sum += data[(size_t)yi * stride + x * 4 + c] - data[(size_t)yo * stride + x * 4 + c];
            }
        }
        for (int y = 0; y < h; ++y) tmp[(size_t)y * stride + x * 4 + 3] = 255;
    }
    memcpy(data, tmp.data(), (size_t)stride * h);
}

bool WallpaperFile(std::wstring& out) {
    // 自测用：FEIZHUO_DESKBOX_WALL 指一张图，渲染结果可复现
    wchar_t env[MAX_PATH] = {0};
    if (GetEnvironmentVariableW(L"FEIZHUO_DESKBOX_WALL", env, MAX_PATH) && env[0]) {
        out = env; return true;
    }
    wchar_t buf[MAX_PATH] = {0};
    if (SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, buf, 0) && buf[0]) {
        out = buf; return true;
    }
    return false;
}

// 拿到（必要时重建）模糊后的壁纸小图；返回 nullptr 表示取不到壁纸
Bitmap* GlassSmallMap() {
    std::wstring path;
    WallpaperFile(path);
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0) return nullptr;

    if (g_glass.small && g_glass.path == path && g_glass.vx == vx &&
        g_glass.vy == vy && g_glass.vw == vw && g_glass.vh == vh)
        return g_glass.small;

    GlassFree();
    g_glass.path = path; g_glass.vx = vx; g_glass.vy = vy; g_glass.vw = vw; g_glass.vh = vh;
    if (path.empty()) return nullptr;

    Bitmap* wall = Bitmap::FromFile(path.c_str());
    if (!wall || wall->GetLastStatus() != Ok || wall->GetWidth() == 0) {
        delete wall; return nullptr;
    }
    int sw = max(8, vw / kGlassDown), sh = max(8, vh / kGlassDown);
    Bitmap* small = new Bitmap(sw, sh, PixelFormat32bppARGB);
    {
        Graphics gg(small);
        gg.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        gg.DrawImage(wall, Rect(0, 0, sw, sh),
                     0, 0, (int)wall->GetWidth(), (int)wall->GetHeight(), UnitPixel);
    }
    delete wall;

    BitmapData bd;
    Rect rc(0, 0, sw, sh);
    if (small->LockBits(&rc, ImageLockModeRead | ImageLockModeWrite,
                        PixelFormat32bppARGB, &bd) == Ok) {
        BoxBlur((BYTE*)bd.Scan0, sw, sh, bd.Stride, kBlurRadius);
        small->UnlockBits(&bd);
    }
    g_glass.small = small;
    return small;
}

// 把"盒子那块位置的模糊壁纸"画到 dest（调用方先裁到圆角）
// 玻璃底图的色彩处理：提一点饱和度，透出来的颜色更像苹果那种"有色玻璃"
ImageAttributes* GlassAttrs() {
    static ImageAttributes* ia = nullptr;
    static bool built = false;
    if (built) return ia;
    built = true;
    const float s = 1.45f;                       // 饱和度倍数
    const float lr = 0.2126f, lg = 0.7152f, lb = 0.0722f;
    ColorMatrix cm = {{
        { lr + (1 - lr) * s, lr - lr * s,       lr - lr * s,       0, 0 },
        { lg - lg * s,       lg + (1 - lg) * s, lg - lg * s,       0, 0 },
        { lb - lb * s,       lb - lb * s,       lb + (1 - lb) * s, 0, 0 },
        { 0, 0, 0, 1, 0 },
        { 0.02f, 0.02f, 0.02f, 0, 1 }
    }};
    ia = new ImageAttributes();
    ia->SetColorMatrix(&cm, ColorMatrixFlagsDefault, ColorAdjustTypeBitmap);
    return ia;
}

void DrawGlassBackdrop(Graphics& g, const RECT& screenRc, RectF dest) {
    Bitmap* sm = GlassSmallMap();
    if (!sm) return;
    int sw = (int)sm->GetWidth(), sh = (int)sm->GetHeight();
    float sx = (float)(screenRc.left   - g_glass.vx) / kGlassDown;
    float sy = (float)(screenRc.top    - g_glass.vy) / kGlassDown;
    float sw2 = (float)RectW(screenRc) / kGlassDown;
    float sh2 = (float)RectH(screenRc) / kGlassDown;
    if (sw2 < 1.0f) sw2 = 1.0f;
    if (sh2 < 1.0f) sh2 = 1.0f;
    // 夹到小图范围内（盒子可能有一半在屏幕外）
    if (sx < 0) { float d = -sx; dest.X += dest.Width * (d / sw2); dest.Width *= 1.0f - d / sw2; sx = 0; sw2 -= d; }
    if (sy < 0) { float d = -sy; dest.Y += dest.Height * (d / sh2); dest.Height *= 1.0f - d / sh2; sy = 0; sh2 -= d; }
    if (sx + sw2 > (float)sw) sw2 = (float)sw - sx;
    if (sy + sh2 > (float)sh) sh2 = (float)sh - sy;
    if (sw2 <= 0 || sh2 <= 0 || dest.Width <= 0 || dest.Height <= 0) return;
    g.DrawImage(sm, dest, sx, sy, sw2, sh2, UnitPixel, GlassAttrs());
}
}  // namespace

// 释放毛玻璃缓存。必须在 GdiplusShutdown 之前调用，否则析构会碰已卸载的 GDI+
void GlassRelease() { GlassFree(); }

// 按像素宽度把文字切成最多两行，第二行放不下就加省略号
static void DrawLabel(Graphics& g, const std::wstring& s, const RectF& rc,
                      Font& f, Brush& br) {
    if (s.empty() || rc.Width < 8) return;

    const float maxW  = rc.Width - 2.0f;
    const float lineH = rc.Height / 2.0f;

    std::vector<std::wstring> lines;
    size_t i = 0;
    for (int ln = 0; ln < 2 && i < s.size(); ++ln) {
        std::wstring line;
        size_t lastSpace = std::wstring::npos;   // 本行最后一个空格在 s 中的位置
        while (i < s.size()) {
            std::wstring t = line + s[i];
            RectF bb;
            g.MeasureString(t.c_str(), (INT)t.size(), &f, PointF(0, 0), &bb);
            if (bb.Width > maxW && !line.empty()) break;
            if (s[i] == L' ') lastSpace = i;
            line = t;
            ++i;
        }
        // 还有下一行时，优先在空格处断开，别把英文单词劈成两半
        if (i < s.size() && lastSpace != std::wstring::npos && lastSpace > 0) {
            i = lastSpace + 1;
            line = s.substr(0, lastSpace);
        }
        if (ln == 1 && i < s.size()) {
            while (!line.empty()) {
                std::wstring t = line + L"\u2026";
                RectF bb;
                g.MeasureString(t.c_str(), (INT)t.size(), &f, PointF(0, 0), &bb);
                if (bb.Width <= maxW) { line = t; break; }
                line.pop_back();
            }
            i = s.size();
        }
        lines.push_back(line);
    }

    StringFormat sf;
    sf.SetAlignment(StringAlignmentCenter);
    sf.SetLineAlignment(StringAlignmentNear);
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    sf.SetTrimming(StringTrimmingNone);

    for (size_t k = 0; k < lines.size(); ++k) {
        if (lines[k].empty()) continue;
        RectF r(rc.X, rc.Y + (float)k * lineH, rc.Width, lineH + 2.0f);
        g.DrawString(lines[k].c_str(), -1, &f, r, &sf, &br);
    }
}

// 像素级 1:1 贴图标。
// GDI+ 的 DrawImage 即使目标尺寸等于原图，也会走插值管线（这里全局是 HighQualityBicubic），
// 半透明的边缘像素会被邻居的颜色污染 —— 这就是那圈白色锯齿。改成最邻近采样即可逐像素复制。
static void BlitIcon(Graphics& g, Bitmap* bmp, int x, int y, int side) {
    if (!bmp) return;
    int iw = (int)bmp->GetWidth(), ih = (int)bmp->GetHeight();
    InterpolationMode oi = g.GetInterpolationMode();
    PixelOffsetMode    op = g.GetPixelOffsetMode();
    // 1:1 用最近邻最锐利；高 DPI 下是"大图缩小"，必须用高质量插值，否则边缘全是锯齿
    g.SetInterpolationMode(side < iw ? InterpolationModeHighQualityBicubic
                                     : InterpolationModeNearestNeighbor);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    g.DrawImage(bmp, Rect(x, y, side, side), 0, 0, iw, ih, UnitPixel);
    g.SetInterpolationMode(oi);
    g.SetPixelOffsetMode(op);
}

// ---------------------------------------------------------------- 绘制全部盒子
void Overlay::DrawAll(Graphics& g, AppConfig& cfg, POINT origin, int w, int h, IconCache* ic, int hoverId, int hoverCell) {
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    g.SetTextRenderingHint(TextRenderingHintAntiAlias);
    g.SetInterpolationMode(InterpolationModeHighQualityBicubic);

    // 选一个系统里存在的中文字体
    const wchar_t* famName = L"Microsoft YaHei UI";
    {
        FontFamily probe(famName);
        if (probe.GetLastStatus() != Ok) famName = L"Microsoft YaHei";
    }
    {
        FontFamily probe(famName);
        if (probe.GetLastStatus() != Ok) famName = L"SimSun";
    }
    FontFamily ff(famName);
    Font fontTitle(&ff, SF(15.0f), FontStyleRegular, UnitPixel);
    Font fontSmall(&ff, SF(12.0f), FontStyleRegular, UnitPixel);
    Font fontLabel(&ff, SF(12.0f), FontStyleRegular, UnitPixel);
    Font fontNote(&ff, SF(13.0f), FontStyleRegular, UnitPixel);
    // 日历盒子用的大字号在建盒子时按需创建（见下面 IsClock 分支）

    // 文字盒子的空内容占位提示（静态，避免每帧构造）
    static const std::wstring kNoteHint = L"双击这里编辑文字";

    StringFormat sfLeft;
    sfLeft.SetAlignment(StringAlignmentNear);
    sfLeft.SetLineAlignment(StringAlignmentCenter);
    sfLeft.SetTrimming(StringTrimmingEllipsisCharacter);
    sfLeft.SetFormatFlags(StringFormatFlagsNoWrap);

    StringFormat sfRight;
    sfRight.SetAlignment(StringAlignmentFar);
    sfRight.SetLineAlignment(StringAlignmentCenter);
    sfRight.SetFormatFlags(StringFormatFlagsNoWrap);

    for (auto& b : cfg.boxes) {
        RECT vis = b.VisibleRect();
        float x  = (float)(vis.left - origin.x);
        float y  = (float)(vis.top  - origin.y);
        float bw = (float)RectW(vis);
        float bh = (float)RectH(vis);
        if (bw < 4 || bh < 4) continue;
        if (x > w || y > h || x + bw < 0 || y + bh < 0) continue;

        int cr = GetRValue(b.color), cg = GetGValue(b.color), cb = GetBValue(b.color);
        int a  = b.alpha < 0 ? 0 : (b.alpha > 255 ? 255 : b.alpha);

        // 毛玻璃盒子：底子是"模糊壁纸 + 白纱"，是浅色的，所以文字要换成深墨色才读得清
        const bool gl = (b.glass != 0);
        auto ink = [gl](int aa) -> Color {
            return gl ? Color((BYTE)aa, 46, 51, 60) : Color((BYTE)aa, 255, 255, 255);
        };

        // 有文件正被拖到盒子上：把盒子变成"玻璃接收区"——
        // 内容区几乎完全透明（分层窗口是逐像素 alpha，下面跟着鼠标的图标一点不挡），
        // 只留 2px 蓝边 + 标题条，和资源管理器里把文件拖到文件夹上的感觉一致。
        bool hover = (hoverId != 0 && b.id == hoverId && !b.collapsed);
        if (hover) {
            GraphicsPath glass;
            AddRoundRect(glass, RectF(x, y, bw, bh), (float)kCornerRadius);
            SolidBrush glassBrush(Color(14, 96, 158, 240));
            g.FillPath(&glassBrush, &glass);
            // 标题条给一层薄底，保证文字读得清（裁到圆角里，不露出直角）
            g.SetClip(&glass);
            SolidBrush headBrush(Color(140, 26, 36, 50));
            g.FillRectangle(&headBrush, x, y, bw, (float)kHeaderHeight);
            g.ResetClip();

            Pen pen(Color(250, 110, 185, 255), 2.0f);
            g.DrawPath(&pen, &glass);

            RectF titleRc(x + 12.0f, y, max(30.0f, bw - 136.0f), (float)kHeaderHeight);
            SolidBrush fg(Color(252, 255, 255, 255));
            g.DrawString(b.name.c_str(), -1, &fontTitle, titleRc, &sfLeft, &fg);
            RectF tipRc(x + bw - 120.0f, y, 100.0f, (float)kHeaderHeight);
            SolidBrush fgTip(Color(250, 160, 220, 255));
            g.DrawString(L"松手放入", -1, &fontSmall, tipRc, &sfRight, &fgTip);

            // 预告落点：虚线格 + 淡蓝块，和资源管理器往文件夹里拖文件时的插入位置一个意思
            if (hoverCell >= 0 && hoverCell <= (int)b.icons.size()) {
                RECT cc = b.CellRect(hoverCell, cfg.padding);
                float iw2 = (float)RectW(cc) + 4.0f;
                float ih2 = (float)RectH(cc) + 4.0f;
                float ix = (float)(cc.left - origin.x) - 2.0f;
                float iy = (float)(cc.top  - origin.y) - 2.0f;
                GraphicsPath slot;
                AddRoundRect(slot, RectF(ix, iy, iw2, ih2), 8.0f);
                SolidBrush slotFill(Color(48, 130, 200, 255));
                g.FillPath(&slotFill, &slot);
                Pen dp(Color(225, 236, 248, 255), 1.5f);
                dp.SetDashStyle(DashStyleDash);
                g.DrawPath(&dp, &slot);
            }
            continue;   // 盒内图标也不画：拖拽期间下方图标必须完全可见
        }

        // 纯底色（不加投影：用户明确不要盒子阴影）
        GraphicsPath body;
        const float rad = gl ? (float)(kCornerRadius + 4) : (float)kCornerRadius;   // 玻璃盒子圆角大一点，更像苹果窗口
        AddRoundRect(body, RectF(x, y, bw, bh), rad);
        if (!gl) {
            Color top((BYTE)min(255, a + 10), (BYTE)min(255, cr + 14),
                      (BYTE)min(255, cg + 14), (BYTE)min(255, cb + 16));
            Color bot((BYTE)a, (BYTE)cr, (BYTE)cg, (BYTE)cb);
            LinearGradientBrush lg(RectF(x, y, bw, bh), top, bot, LinearGradientModeVertical);
            g.FillPath(&lg, &body);
        } else {
            // ---- 苹果风毛玻璃 ----
            RECT boxScreen = { (LONG)(x + origin.x), (LONG)(y + origin.y),
                               (LONG)(x + origin.x + bw), (LONG)(y + origin.y + bh) };
            g.SetClip(&body);
            // 1) 背后那块壁纸的模糊版（取不到壁纸就用浅灰，仍然像玻璃）
            if (GlassSmallMap()) {
                DrawGlassBackdrop(g, boxScreen, RectF(x, y, bw, bh));
            } else {
                LinearGradientBrush fb(RectF(x, y, bw, bh), Color(255, 236, 238, 242),
                                       Color(255, 214, 218, 226), LinearGradientModeVertical);
                g.FillRectangle(&fb, x, y, bw, bh);
            }
            // 2) 白纱：偏亮、偏淡彩，既像磨砂又保证图标文字能看清
            {
                BYTE veilA = (BYTE)max(44, min(88, 48 + a / 8));
                SolidBrush veil(Color(veilA, 255, 255, 255));
                g.FillRectangle(&veil, x, y, bw, bh);
            }
            // 3) 顶部高光 + 底部极淡压暗，制造"玻璃有厚度"的感觉
            {
                LinearGradientBrush gloss(RectF(x, y, bw, bh * 0.34f),
                                          Color(76, 255, 255, 255), Color(0, 255, 255, 255),
                                          LinearGradientModeVertical);
                g.FillRectangle(&gloss, x, y, bw, bh * 0.34f);
                LinearGradientBrush shade(RectF(x, y + bh * 0.55f, bw, bh * 0.45f),
                                          Color(0, 0, 0, 0), Color(26, 24, 30, 40),
                                          LinearGradientModeVertical);
                g.FillRectangle(&shade, x, y + bh * 0.55f, bw, bh * 0.45f);
            }
            g.ResetClip();
            // 4) 双线边：外圈淡影 + 内圈亮白高光（苹果窗口的招牌细节）
            {
                Pen outer(Color(38, 30, 36, 46), 1.0f);
                g.DrawPath(&outer, &body);
                GraphicsPath inner;
                AddRoundRect(inner, RectF(x + 1.0f, y + 1.0f, bw - 2.0f, bh - 2.0f),
                             (float)max(2, kCornerRadius + 3));
                Pen hi(Color(150, 255, 255, 255), 1.2f);
                g.DrawPath(&hi, &inner);
            }
        }
        // 1px 描边，边界清楚但不刺眼（玻璃盒子已经有自己的边，不重复画）
        if (!gl) {
            Pen pen(Color(46, 255, 255, 255), 1.0f);
            g.DrawPath(&pen, &body);
        }

        // 标题栏分隔线
        if (!b.collapsed) {
            Pen sep(gl ? Color(56, 60, 70, 84) : Color(30, 255, 255, 255), 1.0f);
            g.DrawLine(&sep, x + 1.0f, y + (float)kHeaderHeight, x + bw - 1.0f, y + (float)kHeaderHeight);
        }

        // 标题（右缩进留给计数与折叠按钮，避免压字）
        {
            RectF titleRc(x + 12.0f, y, max(30.0f, bw - (b.HasIcons() ? 138.0f : 56.0f)), (float)kHeaderHeight);
            SolidBrush fg(ink(245));
            g.DrawString(b.name.c_str(), -1, &fontTitle, titleRc, &sfLeft, &fg);
        }

        // 图标数量（折叠按钮左侧）—— 便签 / 日历盒子不收图标，不显示计数
        if (b.HasIcons()) {
            wchar_t info[64];
            if (hover) swprintf_s(info, L"松手放入");
            else if (b.locked) swprintf_s(info, L"锁 %d", (int)b.icons.size());
            else          swprintf_s(info, L"%d", (int)b.icons.size());
            RectF infoRc(x + bw - (hover ? 152.0f : 118.0f), y, hover ? 92.0f : 60.0f, (float)kHeaderHeight);
            SolidBrush fg2(hover ? Color(240, 190, 225, 255) : ink(170));
            g.DrawString(info, -1, &fontSmall, infoRc, &sfRight, &fg2);
        }

        // 右上角折叠 / 展开按钮（× / ∨）
        {
            RECT crc = b.CloseRect();
            float bx = (float)(crc.left - origin.x);
            float by = (float)(crc.top  - origin.y);
            float cs = (float)kCloseBtn;
            GraphicsPath btn;
            AddRoundRect(btn, RectF(bx, by, cs, cs), 6.0f);
            SolidBrush bg(gl ? Color(46, 30, 36, 46) : Color(64, 255, 255, 255));
            g.FillPath(&bg, &btn);
            Pen bp(gl ? Color(210, 48, 54, 66) : Color(190, 255, 255, 255), 1.3f);
            float m1 = cs * 0.32f, m2 = cs * 0.68f;
            if (!b.collapsed) {
                g.DrawLine(&bp, bx + m1, by + m1, bx + m2, by + m2);
                g.DrawLine(&bp, bx + m2, by + m1, bx + m1, by + m2);
            } else {
                g.DrawLine(&bp, bx + m1, by + cs * 0.42f, bx + cs * 0.5f, by + m2);
                g.DrawLine(&bp, bx + cs * 0.5f, by + m2, bx + m2, by + cs * 0.42f);
            }
        }

        // 多标签：标题栏下面一条标签条，当前页高亮
        if (b.IsMulti() && !b.collapsed) {
            for (int t = 0; t < b.TabCount(); ++t) {
                RECT tr2 = b.TabRect(t);
                if (tr2.right - origin.x < 0 || tr2.left - origin.x > w) break;   // 超出盒子就不画了
                RectF rf((float)(tr2.left - origin.x), (float)(tr2.top - origin.y),
                         (float)(min(tr2.right, b.rc.right - 6) - tr2.left),
                         (float)(tr2.bottom - tr2.top));
                if (rf.Width < 8) break;
                GraphicsPath tp;
                AddRoundRect(tp, rf, 5.0f);
                bool on = (t == b.activeTab);
                SolidBrush tbg(on ? (gl ? Color(58, 255, 255, 255) : Color(70, 255, 255, 255))
                                    : (gl ? Color(30, 30, 36, 46) : Color(26, 255, 255, 255)));
                g.FillPath(&tbg, &tp);
                SolidBrush tfg(on ? ink(255) : ink(150));
                StringFormat sfTab;
                sfTab.SetAlignment(StringAlignmentCenter);
                sfTab.SetLineAlignment(StringAlignmentCenter);
                sfTab.SetTrimming(StringTrimmingEllipsisCharacter);
                sfTab.SetFormatFlags(StringFormatFlagsNoWrap);
                g.DrawString(b.tabNames[t].c_str(), -1, &fontLabel, rf, &sfTab, &tfg);
            }
        }

        // 日历 / 时钟盒子：中间大号时间，下面一行日期
        if (b.IsClock()) {
            if (!b.collapsed) {
                SYSTEMTIME st;
                GetLocalTime(&st);
                static const wchar_t* kWd[] = { L"日", L"一", L"二", L"三", L"四", L"五", L"六" };
                wchar_t tbuf[16], dbuf[64];
                swprintf_s(tbuf, L"%02d:%02d", st.wHour, st.wMinute);
                swprintf_s(dbuf, L"%d年%d月%d日 星期%ls",
                           st.wYear, st.wMonth, st.wDay, kWd[st.wDayOfWeek]);
                Font fClock(&ff, 40.0f, FontStyleRegular, UnitPixel);
                Font fDate(&ff, 13.0f, FontStyleRegular, UnitPixel);
                RECT cr = b.ContentRect(cfg.padding);
                RectF tr((float)(cr.left - origin.x), (float)(cr.top - origin.y),
                         (float)RectW(cr), (float)RectH(cr));
                if (tr.Width > 20 && tr.Height > 20) {
                    StringFormat sfC;
                    sfC.SetAlignment(StringAlignmentCenter);
                    sfC.SetLineAlignment(StringAlignmentCenter);
                    SolidBrush fg(ink(242));
                    RectF trTime(tr.X, tr.Y, tr.Width, tr.Height * 0.62f);
                    RectF trDate(tr.X, tr.Y + tr.Height * 0.62f, tr.Width, tr.Height * 0.30f);
                    g.DrawString(tbuf, -1, &fClock, trTime, &sfC, &fg);
                    SolidBrush fg2(ink(190));
                    g.DrawString(dbuf, -1, &fDate, trDate, &sfC, &fg2);
                }
            }
            continue;
        }

        // 文字盒子（便签）：只画文字，没有图标
        if (b.IsText()) {
            if (!b.collapsed) {
                RECT cr = b.ContentRect(cfg.padding);
                RectF tr((float)(cr.left - origin.x), (float)(cr.top - origin.y),
                         (float)RectW(cr), (float)RectH(cr));
                if (tr.Width >= 8 && tr.Height >= 8) {
                    StringFormat sfNote;
                    sfNote.SetAlignment(StringAlignmentNear);
                    sfNote.SetLineAlignment(StringAlignmentNear);
                    sfNote.SetTrimming(StringTrimmingEllipsisWord);
                    const bool empty = b.note.empty();
                    SolidBrush tb(empty ? ink(140) : ink(236));
                    const std::wstring& txt = empty ? kNoteHint : b.note;
                    g.DrawString(txt.c_str(), -1, &fontNote, tr, &sfNote, &tb);
                }
            }
            continue;
        }

        // 盒内图标（自绘）
        if (b.collapsed || b.icons.empty()) continue;
        const bool listView = b.IsList();
        // 内容区裁剪：滚出可视范围的图标不能画到标题栏/盒子外
        {
            RECT cr2 = b.ContentRect(cfg.padding);
            g.SetClip(RectF((float)(cr2.left - origin.x), (float)(cr2.top - origin.y),
                            (float)RectW(cr2), (float)RectH(cr2)));
        }
        SolidBrush labelFg(ink(238));
        for (size_t i = 0; i < b.icons.size(); ++i) {
            RECT cell = b.CellRect((int)i, cfg.padding);
            float cx = (float)(cell.left - origin.x);
            float cy = (float)(cell.top  - origin.y);
            float cw = (float)RectW(cell);
            float chh = (float)RectH(cell);
            if (cx > w || cy > h || cx + cw < 0 || cy + chh < 0) continue;

            Bitmap* bmp = ic ? ic->Get(b.icons[i]) : nullptr;

            // 选中态：和桌面单击图标一样的半透明高亮
            if (cfg.IsSelected(b.id, (int)i)) {
                GraphicsPath hp;
                AddRoundRect(hp, RectF(cx + 2.0f, cy + 1.0f, cw - 4.0f, chh - 2.0f),
                             listView ? 4.0f : 8.0f);
                SolidBrush hb(Color(88, 96, 168, 245));
                g.FillPath(&hb, &hp);
                Pen hpen(Color(150, 160, 205, 255), 1.0f);
                g.DrawPath(&hpen, &hp);
            }

            if (listView) {
                // ---- 列表视图：左边一个小图标，右边一行文字（超出省略号）
                int side = kListIconSize;
                if (bmp) {
                    BlitIcon(g, bmp, (int)cx + kListIconX,
                             (int)(cy + (chh - (float)side) / 2.0f), side);
                } else {
                    SolidBrush ph(Color(70, 255, 255, 255));
                    g.FillRectangle(&ph, cx + kListIconX, cy + (chh - side) / 2.0f,
                                    (float)side, (float)side);
                }
                StringFormat sfRow;
                sfRow.SetAlignment(StringAlignmentNear);
                sfRow.SetLineAlignment(StringAlignmentCenter);
                sfRow.SetTrimming(StringTrimmingEllipsisCharacter);
                sfRow.SetFormatFlags(StringFormatFlagsNoWrap);
                float tx = cx + kListIconX + side + kListTextX;
                RectF lr(tx, cy, max(8.0f, cx + cw - tx - 6.0f), chh);
                const std::wstring& nm = ic ? ic->DisplayName(b.icons[i]) : b.icons[i];
                g.DrawString(nm.c_str(), -1, &fontLabel, lr, &sfRow, &labelFg);
                continue;
            }

            if (bmp) {
                int iw = (int)bmp->GetWidth(), ih = (int)bmp->GetHeight();
                int side = (int)min(kIconSize, max(iw, ih));       // 不放大，保持清晰
                int ix = (int)cx + ((int)cw - side) / 2;
                int iy = (int)cy + 3;
                BlitIcon(g, bmp, ix, iy, side);
            } else {
                // 取不到图标时画一个占位方块，避免出现空白格
                SolidBrush ph(Color(70, 255, 255, 255));
                GraphicsPath p;
                AddRoundRect(p, RectF(cx + ((int)cw - 34) / 2.0f, cy + 8.0f, 34.0f, 34.0f), 7.0f);
                g.FillPath(&ph, &p);
            }

            RectF lr(cx + 1.0f, cy + (float)kIconSize + 4.0f, cw - 2.0f, (float)kLabelH);
            DrawLabel(g, ic ? ic->DisplayName(b.icons[i]) : b.icons[i], lr, fontLabel, labelFg);
        }
        g.ResetClip();
    }

    // 拖动中的图标跟着光标走（松手落在盒子外 = 放回桌面）
    if (cfg.dragIdx >= 0) {
        Box* src = cfg.Find(cfg.dragBox);
        if (src && cfg.dragIdx < (int)src->icons.size()) {
            float cx = (float)(cfg.dragPt.x - origin.x) - kCellW / 2.0f;
            float cy = (float)(cfg.dragPt.y - origin.y) - kCellH / 2.0f;
            GraphicsPath hp;
            AddRoundRect(hp, RectF(cx, cy, (float)kCellW, (float)kCellH), 8.0f);
            SolidBrush hb(Color(160, 26, 32, 42));
            g.FillPath(&hb, &hp);
            Pen hpen(Color(130, 200, 210, 235), 1.0f);
            g.DrawPath(&hpen, &hp);
            Bitmap* bmp = ic ? ic->Get(src->icons[cfg.dragIdx]) : nullptr;
            if (bmp) {
                int iw = (int)bmp->GetWidth(), ih = (int)bmp->GetHeight();
                int side = (int)min(kIconSize, max(iw, ih));
                BlitIcon(g, bmp, (int)cx + (kCellW - side) / 2, (int)cy + 3, side);
            }
            RectF lr(cx + 1.0f, cy + (float)kIconSize + 4.0f, (float)kCellW - 2.0f, (float)kLabelH);
            SolidBrush fg(Color(255, 255, 255, 255));
            DrawLabel(g, ic ? ic->DisplayName(src->icons[cfg.dragIdx]) : src->icons[cfg.dragIdx],
                      lr, fontLabel, fg);

            // 多选拖动：右上角标一个 "N" 徽标，让人知道是整批在动
            int selN = 0;
            if (cfg.selBox == cfg.dragBox &&
                std::find(cfg.selIdx.begin(), cfg.selIdx.end(), cfg.dragIdx) != cfg.selIdx.end())
                selN = (int)cfg.selIdx.size();
            if (selN > 1) {
                wchar_t nb[16];
                swprintf_s(nb, L"%d", selN);
                float bx = cx + (float)kCellW - 20.0f, by = cy - 6.0f;
                GraphicsPath bp;
                AddRoundRect(bp, RectF(bx, by, 24.0f, 16.0f), 8.0f);
                SolidBrush bb(Color(235, 62, 132, 250));
                g.FillPath(&bb, &bp);
                StringFormat sfc;
                sfc.SetAlignment(StringAlignmentCenter);
                sfc.SetLineAlignment(StringAlignmentCenter);
                SolidBrush bf(Color(255, 255, 255, 255));
                g.DrawString(nb, -1, &fontSmall, RectF(bx, by, 24.0f, 15.0f), &sfc, &bf);
            }
        }
    }

    // 内容区框选（橡皮筋）：淡蓝填充 + 1px 实线边，和资源管理器框选一个观感
    if (cfg.rubber) {
        RECT r = cfg.rubberRc;
        RectF rf((float)(r.left - origin.x), (float)(r.top - origin.y),
                 (float)(r.right - r.left), (float)(r.bottom - r.top));
        SolidBrush fill(Color(26, 62, 132, 250));
        g.FillRectangle(&fill, rf);
        Pen edge(Color(185, 62, 132, 250), 1.0f);
        g.DrawRectangle(&edge, rf);
    }

    // 拖动盒子时的对齐辅助线：细虚线，横竖贯穿被对齐的两个元素的边界
    if (!cfg.alignLines.empty()) {
        Pen gp(Color(190, 96, 176, 255), 1.0f);
        gp.SetDashStyle(DashStyleDash);
        for (auto& ln : cfg.alignLines) {
            if (RectW(ln) <= 1)      // 竖线
                g.DrawLine(&gp, (float)(ln.left - origin.x), (float)(ln.top - origin.y),
                                 (float)(ln.left - origin.x), (float)(ln.bottom - origin.y));
            else                     // 横线
                g.DrawLine(&gp, (float)(ln.left - origin.x), (float)(ln.top - origin.y),
                                 (float)(ln.right - origin.x), (float)(ln.top - origin.y));
        }
    }
}

// ---------------------------------------------------------------- PNG 编码器
static bool GetPngEncoder(CLSID& clsid) {
    UINT num = 0, size = 0;
    if (GetImageEncodersSize(&num, &size) != Ok || size == 0) return false;
    std::vector<BYTE> buf(size);
    ImageCodecInfo* info = (ImageCodecInfo*)buf.data();
    if (GetImageEncoders(num, size, info) != Ok) return false;
    for (UINT i = 0; i < num; ++i) {
        if (wcscmp(info[i].MimeType, L"image/png") == 0) { clsid = info[i].Clsid; return true; }
    }
    return false;
}

bool Overlay::RenderToPng(AppConfig& cfg, const wchar_t* path, int w, int h, IconCache* ic, int hoverDemo, int hoverCellDemo) {
    // 画布没指定就按所有盒子的并集自适应，并在四周留 16px
    POINT origin = {0, 0};
    if (w <= 0 || h <= 0) {
        if (cfg.boxes.empty()) return false;
        RECT uni = cfg.boxes[0].VisibleRect();
        for (auto& b : cfg.boxes) {
            RECT v = b.VisibleRect();
            uni.left   = min(uni.left,   v.left);
            uni.top    = min(uni.top,    v.top);
            uni.right  = max(uni.right,  v.right);
            uni.bottom = max(uni.bottom, v.bottom);
        }
        origin.x = uni.left - 16;
        origin.y = uni.top - 16;
        w = RectW(uni) + 32;
        h = RectH(uni) + 32;
    }
    if (w <= 0 || h <= 0) return false;

    Bitmap canvas(w, h, PixelFormat32bppARGB);
    {
        Graphics g(&canvas);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAlias);
        // 模拟桌面背景：有壁纸就画壁纸（毛玻璃要看清才准），没有就画深色渐变
        {
            std::wstring wp;
            bool drew = false;
            if (WallpaperFile(wp)) {
                Bitmap* wb = Bitmap::FromFile(wp.c_str());
                if (wb && wb->GetLastStatus() == Ok && wb->GetWidth() > 0) {
                    // 和毛玻璃取样保持一致：壁纸铺满"虚拟屏"，画布只是虚拟屏上的一块，
                    // 所以这里画壁纸对应的那一块（否则背景和玻璃底会对不上）
                    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
                    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
                    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
                    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
                    if (vw <= 0 || vh <= 0) { vx = 0; vy = 0; vw = w; vh = h; }
                    float kx = (float)wb->GetWidth()  / (float)vw;
                    float ky = (float)wb->GetHeight() / (float)vh;
                    g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
                    g.DrawImage(wb, Rect(0, 0, w, h),
                                (float)(origin.x - vx) * kx, (float)(origin.y - vy) * ky,
                                (float)w * kx, (float)h * ky, UnitPixel);
                    drew = true;
                }
                delete wb;
            }
            if (!drew) {
                LinearGradientBrush bg(RectF(0, 0, (float)w, (float)h),
                                       Color(255, 96, 116, 142), Color(255, 38, 50, 66),
                                       LinearGradientModeVertical);
                g.FillRectangle(&bg, 0, 0, w, h);
            }
        }

        DrawAll(g, cfg, origin, w, h, ic, hoverDemo, hoverCellDemo);
    }
    CLSID clsid;
    if (!GetPngEncoder(clsid)) return false;
    return canvas.Save(path, &clsid, nullptr) == Ok;
}

// ---------------------------------------------------------------- 系统拖放（IDropTarget）
// 平时窗口是 WS_EX_TRANSPARENT（鼠标全穿透，交互靠全局钩子）。开始拖东西时临时改成
// "可命中 + 区域=盒子"，shell 就会把 DragEnter/DragOver/Drop 直接投给我们。
class BoxDropTarget : public IDropTarget {
public:
    explicit BoxDropTarget(App* app) : app_(app) {}
    virtual ~BoxDropTarget() = default;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *ppv = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return (ULONG)r;
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject*, DWORD, POINTL pt, DWORD* eff) override {
        UpdateHover(pt);
        if (eff) *eff = DROPEFFECT_MOVE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL pt, DWORD* eff) override {
        UpdateHover(pt);
        if (eff) *eff = DROPEFFECT_MOVE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        if (app_) app_->SetDropHover(0);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL pt, DWORD* eff) override;

private:
    void UpdateHover(POINTL pt);
    App* app_;
    LONG ref_ = 1;
};

void BoxDropTarget::UpdateHover(POINTL pt) {
    if (!app_) return;
    POINT p = { pt.x, pt.y };
    HitPart hp = HIT_NONE;
    int id = app_->Canvas().HitTest(p, &hp);
    bool ok = (id != 0 && hp == HIT_BODY);
    app_->SetDropHover(ok ? id : 0, p);
}

HRESULT BoxDropTarget::Drop(IDataObject* data, DWORD, POINTL pt, DWORD* eff) {
    if (eff) *eff = DROPEFFECT_MOVE;
    if (!app_) return S_OK;
    app_->EndDropModeSoon();

    POINT p = { pt.x, pt.y };
    HitPart hp = HIT_NONE;
    int id = app_->Canvas().HitTest(p, &hp);
    if (id == 0 || hp != HIT_BODY) { app_->SetDropHover(0); return S_OK; }

    Box* b = app_->Config().Find(id);
    if (!b) { app_->SetDropHover(0); return S_OK; }
    if (!data) { app_->SetDropHover(0); return S_OK; }

    FORMATETC fe = { CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM st;
    if (FAILED(data->GetData(&fe, &st))) {
        Log(L"拖放: 拖来的不是文件（没有 CF_HDROP），忽略");
        app_->SetDropHover(0);
        return S_OK;
    }

    int at = app_->dropHoverCell;
    int moved = 0;
    HDROP hd = (HDROP)GlobalLock(st.hGlobal);
    if (hd) {
        UINT n = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < n; ++i) {
            wchar_t path[1024] = {0};
            if (!DragQueryFileW(hd, i, path, 1024)) continue;
            bool already = false;
            for (auto& q : b->icons) if (_wcsicmp(q.c_str(), path) == 0) { already = true; break; }
            if (already) continue;
            if (app_->AdoptIcon(*b, path, at)) {
                ++moved;
                if (at >= 0) ++at;
                Log(L"拖放即入: %ls -> 盒子 %d（共 %d 个）", path, b->id, (int)b->icons.size());
            }
        }
        GlobalUnlock(st.hGlobal);
    }
    ReleaseStgMedium(&st);

    app_->SetDropHover(0);
    if (moved > 0) {
        app_->LayoutBox(*b, false);
        app_->Save();
        app_->IconArt().DropDesktopMap();
        app_->Repaint();
    }
    return S_OK;
}

void Overlay::ApplyDropRegion() {
    if (!hwnd_ || !cfg_) return;
    HRGN all = CreateRectRgn(0, 0, 0, 0);
    for (auto& b : cfg_->boxes) {
        RECT v = b.VisibleRect();
        OffsetRect(&v, -origin_.x, -origin_.y);
        HRGN r = CreateRectRgnIndirect(&v);
        if (r) { CombineRgn(all, all, r, RGN_OR); DeleteObject(r); }
    }
    if (!SetWindowRgn(hwnd_, all, TRUE)) {
        Log(L"SetWindowRgn 失败 err=%u", GetLastError());
        DeleteObject(all);
        return;
    }
}

void Overlay::SetDropMode(bool on) {
    if (!hwnd_) return;
    if (dropMode_ == on) return;

    LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
    if (on) {
        if (w_ <= 0) { dirty_ = true; Paint(true); }   // 保证 origin_ 有效，区域才不会偏
        ex &= ~(LONG_PTR)WS_EX_TRANSPARENT;
        SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex);

        // 区域只包住盒子：区域外的桌面照常接收点击，不会被这块画布占住
        HRGN all = CreateRectRgn(0, 0, 0, 0);
        if (cfg_) {
            for (auto& b : cfg_->boxes) {
                RECT v = b.VisibleRect();
                OffsetRect(&v, -origin_.x, -origin_.y);
                HRGN r = CreateRectRgnIndirect(&v);
                if (r) { CombineRgn(all, all, r, RGN_OR); DeleteObject(r); }
            }
        }
        if (!SetWindowRgn(hwnd_, all, TRUE)) {
            Log(L"SetWindowRgn 失败 err=%u，退回鼠标穿透", GetLastError());
            DeleteObject(all);
            ex |= WS_EX_TRANSPARENT;
            SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex);
            return;
        }
        dropMode_ = true;
        Log(L"拖放模式: 开（窗口区域=盒子，接收系统拖放）");
    } else {
        SetWindowRgn(hwnd_, nullptr, TRUE);
        ex |= WS_EX_TRANSPARENT;
        SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex);
        dropMode_ = false;
        Log(L"拖放模式: 关（恢复鼠标穿透）");
    }
    EnsureZOrder();
}

// ---------------------------------------------------------------- 窗口
static LRESULT CALLBACK OverlayProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_ERASEBKGND) return 1;      // 分层窗口自己管绘制
    return DefWindowProcW(h, m, w, l);
}

static void RegisterOverlayClass() {
    static bool done = false;
    if (done) return;
    WNDCLASSEXW wc = {0};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = OverlayProc;
    wc.hInstance     = GetModuleHandleW(nullptr);
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = OVERLAY_CLASS;
    RegisterClassExW(&wc);
    done = true;
}

bool Overlay::Create(HWND defView, HWND listView) {
    Destroy();
    defView_  = defView;
    listView_ = listView;

    RegisterOverlayClass();

    // WS_EX_TRANSPARENT 让鼠标事件穿透到桌面（交互由全局钩子负责）
    hwnd_ = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
        OVERLAY_CLASS, L"", WS_POPUP,
        0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwnd_) {
        Log(L"Overlay CreateWindowEx 失败 err=%u", GetLastError());
        return false;
    }

    LONG_PTR style = GetWindowLongPtrW(hwnd_, GWL_STYLE);
    style = (style & ~(WS_POPUP | WS_CAPTION | WS_THICKFRAME)) | WS_CHILD | WS_CLIPSIBLINGS;
    SetWindowLongPtrW(hwnd_, GWL_STYLE, style);

    if (!SetParent(hwnd_, defView)) {
        Log(L"Overlay SetParent 失败 err=%u", GetLastError());
    }
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    EnsureZOrder();

    // 注册系统拖放接收（失败也不致命：还有钩子那条兜底路径）
    if (!dropTarget_) dropTarget_ = new BoxDropTarget(&App::Get());
    HRESULT hr = RegisterDragDrop(hwnd_, dropTarget_);
    if (FAILED(hr)) Log(L"RegisterDragDrop 失败 hr=0x%08X", (unsigned)hr);
    else            Log(L"RegisterDragDrop 成功，可接收系统拖放");

    Log(L"Overlay 创建成功 hwnd=%p parent=%p", (void*)hwnd_, (void*)GetParent(hwnd_));
    return true;
}

void Overlay::Destroy() {
    if (hwnd_ && dropTarget_) RevokeDragDrop(hwnd_);
    if (dropTarget_) { dropTarget_->Release(); dropTarget_ = nullptr; }
    ReleaseSurface();
    if (hwnd_) { DestroyWindow(hwnd_); hwnd_ = nullptr; }
}

void Overlay::EnsureZOrder() const {
    if (!hwnd_) return;
    SetWindowPos(hwnd_, HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

void Overlay::ReleaseSurface() {
    if (memDC_) {
        if (oldBmp_) SelectObject(memDC_, oldBmp_);
        DeleteDC(memDC_);
        memDC_ = nullptr;
    }
    if (hbm_) { DeleteObject(hbm_); hbm_ = nullptr; }
    bits_   = nullptr;
    oldBmp_ = nullptr;
    w_ = h_ = 0;
}

void Overlay::EnsureSurface(int w, int h) {
    if (w == w_ && h == h_ && memDC_) return;
    ReleaseSurface();
    if (w <= 0 || h <= 0) return;

    HDC screen = GetDC(nullptr);
    BITMAPINFO bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = w;
    bi.bmiHeader.biHeight      = -h;     // 自上而下
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    hbm_ = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!hbm_) return;

    memDC_  = CreateCompatibleDC(nullptr);
    oldBmp_ = SelectObject(memDC_, hbm_);
    bits_   = bits;
    w_ = w;
    h_ = h;
}

int Overlay::HitTest(POINT pt, HitPart* part) const {
    if (part) *part = HIT_NONE;
    if (!cfg_ || !cfg_->visible) return 0;

    for (int i = (int)cfg_->boxes.size() - 1; i >= 0; --i) {
        const Box& b = cfg_->boxes[i];
        RECT vis = b.VisibleRect();
        if (!PtInRect2(vis, pt)) continue;

        if (PtInRect2(b.CloseRect(), pt)) { if (part) *part = HIT_CLOSE; return b.id; }

        if (b.collapsed) {
            if (part) *part = HIT_HEADER;
            return b.id;
        }

        RECT hdr = b.HeaderRect();
        bool onL = pt.x < b.rc.left + kResizeBorder;
        bool onR = pt.x >= b.rc.right - kResizeBorder;
        bool onT = pt.y < b.rc.top + kResizeBorder;
        bool onB = pt.y >= b.rc.bottom - kResizeBorder;

        if (!b.locked && (onL || onR || onT || onB)) {
            if (part) {
                if (onT && onL)      *part = HIT_TL;
                else if (onT && onR) *part = HIT_TR;
                else if (onB && onL) *part = HIT_BL;
                else if (onB && onR) *part = HIT_BR;
                else if (onL)        *part = HIT_L;
                else if (onR)        *part = HIT_R;
                else if (onT)        *part = HIT_T;
                else                 *part = HIT_B;
            }
            return b.id;
        }
        if (PtInRect2(hdr, pt)) { if (part) *part = HIT_HEADER; return b.id; }
        // 多标签：标签条单独算命中，点标签切页而不是拖盒子
        if (b.TabIndexAt(pt) >= 0) { if (part) *part = HIT_TAB; return b.id; }
        if (part) *part = HIT_BODY;
        return b.id;
    }
    return 0;
}

void Overlay::Paint(bool force) {
    if (!hwnd_ || !cfg_) return;
    if (!dirty_ && !force) return;
    dirty_ = false;

    if (!cfg_->visible || cfg_->boxes.empty()) {
        ShowWindow(hwnd_, SW_HIDE);
        return;
    }

    // 所有盒子的并集（含 2px 描边余量）
    RECT uni = cfg_->boxes[0].VisibleRect();
    for (auto& b : cfg_->boxes) {
        RECT v = b.VisibleRect();
        uni.left   = min(uni.left,   v.left);
        uni.top    = min(uni.top,    v.top);
        uni.right  = max(uni.right,  v.right);
        uni.bottom = max(uni.bottom, v.bottom);
    }
    uni.left   -= kShadowPad;
    uni.top    -= kShadowPad;
    uni.right  += kShadowPad;
    uni.bottom += kShadowPad;

    // 拖图标时把跟随中的图标也算进来，避免它被画布裁掉
    if (cfg_->dragIdx >= 0) {
        uni.left   = min(uni.left,   cfg_->dragPt.x - kCellW);
        uni.top    = min(uni.top,    cfg_->dragPt.y - kCellH);
        uni.right  = max(uni.right,  cfg_->dragPt.x + kCellW);
        uni.bottom = max(uni.bottom, cfg_->dragPt.y + kCellH);
    }

    int w = RectW(uni), h = RectH(uni);
    if (w <= 0 || h <= 0) { ShowWindow(hwnd_, SW_HIDE); return; }

    EnsureSurface(w, h);
    if (!memDC_ || !bits_) return;
    origin_ = { uni.left, uni.top };

    {
        Bitmap bmp(w, h, w * 4, PixelFormat32bppARGB, (BYTE*)bits_);
        Graphics g(&bmp);
        g.Clear(Color(0, 0, 0, 0));
        DrawAll(g, *cfg_, origin_, w, h, icons_, hoverId_, hoverCell_);
    }

    // GDI+ 输出直通 alpha，UpdateLayeredWindow 要求预乘 alpha
    {
        BYTE* p = (BYTE*)bits_;
        size_t total = (size_t)w * h;
        for (size_t i = 0; i < total; ++i, p += 4) {
            BYTE a = p[3];
            if (a == 0) { p[0] = p[1] = p[2] = 0; }
            else if (a != 255) {
                p[0] = (BYTE)(p[0] * a / 255);
                p[1] = (BYTE)(p[1] * a / 255);
                p[2] = (BYTE)(p[2] * a / 255);
            }
        }
    }

    HDC screen = GetDC(nullptr);
    POINT dst  = { uni.left, uni.top };
    SIZE  size = { w, h };
    POINT src  = { 0, 0 };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    BOOL ok = UpdateLayeredWindow(hwnd_, screen, &dst, &size, memDC_, &src, 0, &bf, ULW_ALPHA);
    ReleaseDC(nullptr, screen);

    if (!ok) {
        static int dbg = 0;
        if (dbg < 5) { Log(L"Paint 失败: %dx%d dst=(%d,%d) err=%u", w, h, uni.left, uni.top, GetLastError()); ++dbg; }
    }
    if (dropMode_) ApplyDropRegion();   // 盒子动了的话区域要跟着改
    EnsureZOrder();
}
