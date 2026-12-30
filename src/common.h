// common.h —— 公共头文件、全局常量与工具函数声明
#pragma once

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <objidl.h>
#include <gdiplus.h>

#include <string>
#include <vector>
#include <map>
#include <cstdio>
#include <cstdarg>
#include <cwchar>
#include <cstdlib>
#include <algorithm>

using std::max;
using std::min;

// ---------------------------------------------------------------- 自定义消息
#define WM_DESKBOX_TRAY    (WM_APP + 1)   // 托盘图标回调
#define WM_DESKBOX_PAINT   (WM_APP + 2)   // 请求重绘
#define WM_DESKBOX_BOXMENU (WM_APP + 3)   // 请求弹出盒子右键菜单  wParam=boxId lParam=pt
#define WM_DESKBOX_DRAGEND (WM_APP + 4)   // 拖拽/改大小结束  wParam=boxId
#define WM_DESKBOX_ACTION  (WM_APP + 5)   // 通用命令（菜单项）
#define WM_DESKBOX_CURSOR  (WM_APP + 6)   // 钩子请求修正鼠标光标（桌面会把它改回箭头）
#define WM_DESKBOX_QUICK_SYNC (WM_APP + 7) // 拖放结束，立即与桌面同步（认领新拖入的图标）
#define WM_DESKBOX_ICONMENU   (WM_APP + 8) // 请求弹出盒内图标右键菜单 wParam=boxId lParam=MAKELPARAM(idx, pt.x<<16?) 见实现
#define WM_DESKBOX_KEYACTION  (WM_APP + 9) // 键盘操作：wParam=1 放回桌面 / 2 全选 / 3 移动选择 lParam=MAKELONG(dx,dy)
#define WM_DESKBOX_RUBBER     (WM_APP + 10)// 框选刷新：wParam=1 结束（落定选择）/ 0 进行中（只需重绘）
#define WM_DESKBOX_UPDATE_READY (WM_APP + 11) // 启动时的后台更新检查抓到了新版本，请宿主窗口弹提示

// ---------------------------------------------------------------- 应用信息
#define APP_NAME        L"FeiZhuoDeskBox"
#define APP_TITLE       L"桌面盒子"
#define OVERLAY_CLASS   L"FeiZhuoDeskBoxOverlayWnd"
#define HOST_CLASS      L"FeiZhuoDeskBoxHostWnd"

// ---------------------------------------------------------------- 外观常量
// v20：所有像素常量都按"100% 缩放"的设计值写，运行期乘 kScale 得到真实像素。
// 这样 150% / 200% 缩放的屏幕上盒子、图标、字体都是同样大小，不会显得又小又糊。
inline float kScale = 1.0f;
inline int   S(int v)  { return (int)(v * kScale + (v >= 0 ? 0.5f : -0.5f)); }
inline float SF(float v){ return v * kScale; }

// 设计基准值（不改）
static const int kB_HeaderHeight = 30;
static const int kB_CornerRadius = 10;
static const int kB_Padding      = 10;
static const int kB_ResizeBorder = 7;
static const int kB_CloseBtn     = 22;
static const int kB_CloseBtnPad  = 5;
static const int kB_ShadowPad    = 2;
static const int kB_MinBoxW      = 160;
static const int kB_MinBoxH      = 90;
static const int kB_DefaultBoxW  = 340;
static const int kB_DefaultBoxH  = 300;
static const int kB_LabelH       = 32;
static const int kB_EdgeSnap     = 16;
static const int kB_SnapGap      = 8;
static const int kB_ListRowH     = 26;
static const int kB_ListIconSize = 18;
static const int kB_ListIconX    = 8;
static const int kB_ListTextX    = 8;
static const int kB_TabStripH    = 26;
static const int kB_TabMinW      = 46;
static const int kB_TabMaxW      = 132;

// 运行期值（ApplyUiScale 按 kScale 重算）
inline int kHeaderHeight = 30;   // 盒子标题栏高度（px）
inline int kCornerRadius = 10;   // 圆角半径
inline int kPadding      = 10;   // 盒内边距
inline int kResizeBorder = 7;    // 可拖拽改大小的边缘宽度
inline int kCloseBtn     = 22;   // 标题栏右上角的折叠按钮边长
inline int kCloseBtnPad  = 5;    // 按钮距右/上边距离
inline int kShadowPad    = 2;    // 分层窗口四周留白（不再画阴影，留 2px 防裁切描边）
inline int kMinBoxW      = 160;
inline int kMinBoxH      = 90;
inline int kDefaultBoxW  = 340;
inline int kDefaultBoxH  = 300;

// ---- 盒内自绘图标（盒子自己画图标，桌面真图标被移到屏幕外"停车"）
inline int kIconSize     = 48;   // 图标绘制边长（可随"图标大小"档位变化）
inline int kCellW        = 78;   // 图标格子宽
inline int kCellH        = 88;   // 图标格子高（图标 + 两行文字）
inline int kLabelH       = 32;   // 图标下方文字区高度
inline int kEdgeSnap     = 16;   // 松手后吸附屏幕边缘的距离
inline int kSnapGap      = 8;    // 吸附后离屏幕边缘留的缝隙

// ---- 列表视图（每行一个小图标 + 一行文字，像资源管理器的"详细信息"）
inline int kListRowH     = 26;   // 每行高度
inline int kListIconSize = 18;   // 列表视图里的小图标边长
inline int kListIconX    = 8;    // 小图标距行左边
inline int kListTextX    = 8;    // 文字距小图标右边
inline int kTabStripH    = 26;   // 多标签盒子顶部标签条高度
inline int kTabMinW      = 46;
inline int kTabMaxW      = 132;

// true = 已经进入界面循环，可以弹提示框；命令行自测路径保持 false，避免弹窗卡住脚本
inline bool g_showDialogs = false;

// 按缩放比重新算一遍全部像素常量（s：1.0 = 100%）
inline void ApplyUiScale(float s) {
    if (s < 1.0f)  s = 1.0f;
    if (s > 3.0f)  s = 3.0f;
    kScale = s;
    kHeaderHeight = S(kB_HeaderHeight);
    kCornerRadius = S(kB_CornerRadius);
    kPadding      = S(kB_Padding);
    kResizeBorder = S(kB_ResizeBorder);
    kCloseBtn     = S(kB_CloseBtn);
    kCloseBtnPad  = S(kB_CloseBtnPad);
    kShadowPad    = S(kB_ShadowPad);
    kMinBoxW      = S(kB_MinBoxW);
    kMinBoxH      = S(kB_MinBoxH);
    kDefaultBoxW  = S(kB_DefaultBoxW);
    kDefaultBoxH  = S(kB_DefaultBoxH);
    kLabelH       = S(kB_LabelH);
    kEdgeSnap     = S(kB_EdgeSnap);
    kSnapGap      = S(kB_SnapGap);
    kListRowH     = S(kB_ListRowH);
    kListIconSize = S(kB_ListIconSize);
    kListIconX    = S(kB_ListIconX);
    kListTextX    = S(kB_ListTextX);
    kTabStripH    = S(kB_TabStripH);
    kTabMinW      = S(kB_TabMinW);
    kTabMaxW      = S(kB_TabMaxW);
}

// ---------------------------------------------------------------- 命中部位
enum HitPart {
    HIT_NONE = 0,
    HIT_BODY,        // 盒子内容区（空白处可拖动；落在图标上放行给桌面）
    HIT_HEADER,      // 标题栏（可拖动、双击卷起、右键菜单）
    HIT_CLOSE,       // 标题栏右上角的折叠/展开按钮
    HIT_TAB,         // 多标签盒子顶部的标签条
    HIT_L, HIT_R, HIT_T, HIT_B, HIT_TL, HIT_TR, HIT_BL, HIT_BR
};

// ---------------------------------------------------------------- 主题色
struct ThemeColor {
    const wchar_t* name;
    COLORREF       rgb;
};

static const ThemeColor kThemeColors[] = {
    { L"石墨黑", RGB(0x2B, 0x2F, 0x38) },
    { L"深海蓝", RGB(0x1E, 0x4B, 0x8C) },
    { L"松石绿", RGB(0x1B, 0x6E, 0x5A) },
    { L"暖沙棕", RGB(0x6B, 0x4C, 0x33) },
    { L"暮光紫", RGB(0x4A, 0x35, 0x70) },
    { L"浅雾灰", RGB(0x9A, 0xA3, 0xAE) },
};
static const int kThemeColorCount = (int)(sizeof(kThemeColors) / sizeof(kThemeColors[0]));

// ---------------------------------------------------------------- 工具函数
inline void ClampRect(RECT& rc) {
    if (rc.right - rc.left < kMinBoxW) rc.right = rc.left + kMinBoxW;
    if (rc.bottom - rc.top < kMinBoxH) rc.bottom = rc.top + kMinBoxH;
}

inline bool PtInRect2(const RECT& rc, POINT pt) {
    return pt.x >= rc.left && pt.x < rc.right && pt.y >= rc.top && pt.y < rc.bottom;
}

inline int RectW(const RECT& rc) { return rc.right - rc.left; }
inline int RectH(const RECT& rc) { return rc.bottom - rc.top; }

// 命中部位 -> 鼠标光标（拉伸边缘显示双向箭头）
inline bool IsResizePart(HitPart p) {
    return p == HIT_L || p == HIT_R || p == HIT_T || p == HIT_B ||
           p == HIT_TL || p == HIT_TR || p == HIT_BL || p == HIT_BR;
}

inline LPCWSTR CursorIdForPart(HitPart p) {
    switch (p) {
    case HIT_L: case HIT_R:               return IDC_SIZEWE;
    case HIT_T: case HIT_B:               return IDC_SIZENS;
    case HIT_TL: case HIT_BR:             return IDC_SIZENWSE;
    case HIT_TR: case HIT_BL:             return IDC_SIZENESW;
    case HIT_CLOSE:                       return IDC_HAND;
    default:                              return IDC_ARROW;
    }
}

// UTF-8 <-> UTF-16
std::wstring Utf8ToW(const std::string& s);
std::string  WToUtf8(const std::wstring& s);

// 简易日志（输出到 %APPDATA%\DeskBox\deskbox.log，便于排错）
void Log(const wchar_t* fmt, ...);

// 桌面目录 & 在桌面创建 .lnk 快捷方式（重名自动加序号）
std::wstring DesktopDirectory();
bool CreateDesktopShortcut(const std::wstring& target, std::wstring& outLnk, std::wstring& outShowName);
