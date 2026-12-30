// overlay.h —— 盒子绘制层（分层窗口，浮在桌面图标之上）
// 盒内的图标由本层自己绘制；盒子里的文件真的存在磁盘目录里。
#pragma once
#include "common.h"
#include "config.h"
#include "icons.h"
#include <ole2.h>

// 释放毛玻璃底图缓存（必须在 GdiplusShutdown 之前调用）
void GlassRelease();

class App;
class BoxDropTarget;

class Overlay {
public:
    bool Create(HWND defView, HWND listView);
    void Destroy();

    void SetModel(AppConfig* cfg) { cfg_ = cfg; }
    void SetIcons(IconCache* ic)  { icons_ = ic; }

    // 拖拽期间打开"系统拖放接收"：去掉鼠标穿透 + 窗口区域限定成盒子那一块，
    // 这样 shell 会把 DragEnter/DragOver/Drop 直接投给我们（和 Coodesker 同机制）。
    // 平时保持 WS_EX_TRANSPARENT，鼠标完全穿透，交互全交给全局钩子。
    void SetDropMode(bool on);
    bool InDropMode() const { return dropMode_; }

    // 标记需要重绘，下次 Tick 时统一绘制（避免高频刷新）
    void Invalidate() { dirty_ = true; }
    // 立即重绘
    void Paint(bool force = false);

    // 正在被拖放悬停的盒子（拖文件到盒子上时变成玻璃接收区，能看到下面的图标）
    void SetHover(int id, int cell = -1) {
        if (hoverId_ != id || hoverCell_ != cell) { hoverId_ = id; hoverCell_ = cell; dirty_ = true; }
    }

    // 把本窗口重新压回图标层上方（壁纸切换 / explorer 重绘后会跑到上面）
    void EnsureZOrder() const;

    HWND Hwnd() const { return hwnd_; }

    // 命中测试：返回盒子 id（0 表示未命中），part 返回具体部位
    int HitTest(POINT screenPt, HitPart* part) const;

    // 把全部盒子画到任意 Graphics 上（origin = 画布左上角对应的屏幕坐标）
    static void DrawAll(Gdiplus::Graphics& g, AppConfig& cfg, POINT origin,
                        int w, int h, IconCache* ic, int hoverId = 0, int hoverCell = -1);

    // 离屏渲染成 PNG：完全不接触屏幕，用于无干扰地检查外观
    static bool RenderToPng(AppConfig& cfg, const wchar_t* path, int w, int h, IconCache* ic,
                            int hoverId = 0, int hoverCell = -1);

private:
    void EnsureSurface(int w, int h);
    void ReleaseSurface();
    void ApplyDropRegion();

    HWND  hwnd_     = nullptr;
    HWND  defView_  = nullptr;
    HWND  listView_ = nullptr;
    AppConfig* cfg_ = nullptr;
    IconCache* icons_ = nullptr;
    bool  dirty_    = true;
    bool  dropMode_ = false;   // 是否处于“接收系统拖放”状态
    BoxDropTarget* dropTarget_ = nullptr;
    int   hoverId_  = 0;   // 拖放悬停的盒子 id（0 = 无）
    int   hoverCell_ = -1; // 预告落点格子

    int   w_ = 0, h_ = 0;
    POINT origin_ = {0, 0};
    HDC     memDC_  = nullptr;
    HBITMAP hbm_    = nullptr;
    HGDIOBJ oldBmp_ = nullptr;
    void*   bits_   = nullptr;
};
