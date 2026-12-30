// desktop_icons.h —— 桌面图标层（explorer 的 SysListView32）跨进程访问
#pragma once
#include "common.h"

struct DesktopItem {
    int          index = 0;
    std::wstring name;              // 图标显示名（如 "我的电脑"、"微信"）
    POINT        pt    = {0, 0};    // ListView 客户区坐标（图标左上角）
};

class DesktopIcons {
public:
    ~DesktopIcons() { Detach(); }

    // 找到桌面图标窗口并打开 explorer 进程；成功返回 true
    bool Attach();
    void Detach();
    bool Ready() const { return hLV_ != nullptr; }

    HWND ListView() const { return hLV_; }
    HWND DefView()  const { return hDef_; }
    HWND Owner()    const { return hProgman_; }

    // 枚举全部图标（名称 + 位置）
    bool Refresh();

    const std::vector<DesktopItem>& Items() const { return items_; }
    const DesktopItem* Find(const std::wstring& name) const;

    // 当前被选中的图标名（松手那一刻用它认出“用户正在拖的东西”，
    // 不用等 ListView 把坐标写回去，所以能做到松手即入盒）
    std::vector<std::wstring> SelectedNames();

    // 设置图标位置（ListView 客户区坐标）
    bool SetItemPos(int index, POINT pt);

    // 坐标换算
    bool ClientToScreenPt(POINT& pt) const;   // 客户区 -> 屏幕
    bool ScreenToClientPt(POINT& pt) const;   // 屏幕 -> 客户区
    RECT ClientRectOnScreen() const;          // 客户区在屏幕上的矩形

    // 让 ListView 重绘（跨进程）
    void Redraw() const;

    // 冻结/恢复桌面重绘：批量改图标位置时用，用户看不到图标跳动
    void SetRedraw(bool on) const;

    // 真实图标单元格尺寸（LVM_GETITEMSPACING），桌面网格用它而不是 SM_*ICONSPACING
    bool GetItemSpacing(int& cx, int& cy) const;
    bool AutoArrange() const;   // 桌面是否开启“自动排列图标”

private:
    std::wstring GetItemText(int index);
    void ReleaseRemote();

    HWND   hLV_      = nullptr;
    HWND   hDef_     = nullptr;
    HWND   hProgman_ = nullptr;
    HANDLE hProc_    = nullptr;
    void*  remoteLV_ = nullptr;     // 远端 LVITEM 结构
    void*  remoteTxt_= nullptr;     // 远端文本缓冲
    void*  remotePt_ = nullptr;     // 远端 POINT
    std::vector<DesktopItem> items_;
};
