// interaction.h —— 全局低级鼠标钩子：拖动盒子 / 改大小 / 双击卷起 / 右键菜单
#pragma once
#include "common.h"
#include "app.h"

class Interaction {
public:
    void Install(App* app);
    void Uninstall();
    bool Active() const { return mode_ != Mode::None; }

    // 由主消息循环调用
    void ShowBoxMenu(int boxId, POINT screenPt);
    void ShowIconMenu(int boxId, int index, POINT screenPt);
    bool PromptRename(HWND owner, std::wstring& value);
    // 就地重命名：编辑框直接盖在盒子标题上（盒子在屏幕最上面也不会跑出屏幕）
    void InlineRename(int boxId);
    // 文字盒子：内容区就地多行编辑（Enter 换行 / Ctrl+Enter 保存 / Esc 取消）
    void EditNote(int boxId);
    // 选文件夹（映射盒子用）
    static bool PickFolder(HWND owner, const std::wstring& title, std::wstring& out);

    // 钩子里设过光标后，主线程再设一次（桌面会把它改回箭头）
    HCURSOR Cursor() const { return cursor_; }

private:
    enum class Mode { None, Move, Resize, Press, DragIcon, Rubber };

    static LRESULT CALLBACK HookProc(int nCode, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK KbProc(int nCode, WPARAM wp, LPARAM lp);
    bool OnMouse(WPARAM wp, const MSLLHOOKSTRUCT* ms);
    bool OnKey(WPARAM wp, const KBDLLHOOKSTRUCT* ks);
    void UpdateRubber(POINT pt, bool additive);
    static bool IsDesktopForeground();
    static bool IsDesktopPoint(POINT pt);
    bool HitAnyIcon(POINT screen) const;
    void SetCursorFor(POINT pt, bool dragging);

    App*    app_  = nullptr;
    Mode    mode_ = Mode::None;
    int     boxId_ = 0;
    int     iconIdx_ = -1;
    HitPart part_  = HIT_NONE;
    POINT   grab_  = {0, 0};
    RECT    startRc_ = {0, 0, 0, 0};
    HCURSOR cursor_ = nullptr;

    DWORD  lastDownTick_ = 0;
    int    lastDownBox_  = 0;
    int    lastDownIcon_ = -1;
    int    lastDownTab_  = -1;   // 多标签：上次点的是哪一页
    // 标签条右键菜单
    int    tabMenuBox_  = 0;
    int    tabMenuTab_  = -1;
    POINT  lastDownPt_   = {0, 0};

    // 右键：按下时记住是哪个盒子的哪一格，抬起时按同一处弹菜单
    int    rBox_  = 0;
    int    rIcon_ = -1;
    bool   rHeader_ = false;

    static Interaction* s_self;
    static HHOOK        s_hook;
    static HHOOK        s_kb;      // 键盘钩子（方向键 / Ctrl+A / Delete）
    bool rubberAdd_ = false;       // 本次框选是否按着 Ctrl 累加
};
