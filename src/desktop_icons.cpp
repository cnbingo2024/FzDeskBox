// desktop_icons.cpp —— 桌面图标读写实现
// 关键点：
//   1) 桌面图标是 explorer.exe 里的 SysListView32，本进程要用“远端内存 + SendMessage”
//      的方式访问，因为 LVM_* 里带指针的消息跨进程时指针必须指向目标进程地址空间。
//   2) LVM_GETITEMTEXTW 需要远端 LVITEM + 远端文本缓冲。
//   3) LVM_SETITEMPOSITION32 需要远端 POINT。
#include "desktop_icons.h"

#define REMOTE_POINT_SIZE 64

// 查找桌面图标窗口（兼容正常桌面与 WorkerW 壁纸轮播结构）
static HWND FindDesktopListView(HWND* outDefView, HWND* outOwner) {
    HWND progman = FindWindowW(L"Progman", nullptr);
    HWND defView = nullptr;

    if (progman) {
        defView = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr);
    }
    if (!defView) {
        // Win10/11 壁纸轮播时：SHELLDLL_DefView 被挂到某个 WorkerW 下
        struct Ctx { HWND def; } ctx{ nullptr };
        EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
            wchar_t cls[64] = {0};
            GetClassNameW(hwnd, cls, 64);
            if (wcscmp(cls, L"WorkerW") != 0) return TRUE;
            HWND d = FindWindowExW(hwnd, nullptr, L"SHELLDLL_DefView", nullptr);
            if (d) {
                ((Ctx*)lp)->def = d;
                return FALSE;
            }
            return TRUE;
        }, (LPARAM)&ctx);
        defView = ctx.def;
        if (defView) {
            HWND parent = GetParent(defView);
            progman = parent ? parent : progman;
        }
    }
    if (!defView) return nullptr;

    HWND lv = FindWindowExW(defView, nullptr, L"SysListView32", nullptr);
    if (!lv) return nullptr;

    if (outDefView) *outDefView = defView;
    if (outOwner)   *outOwner   = GetParent(defView);
    return lv;
}

bool DesktopIcons::Attach() {
    Detach();

    HWND lv = FindDesktopListView(&hDef_, &hProgman_);
    if (!lv) {
        Log(L"Attach: 未找到桌面图标窗口");
        return false;
    }
    hLV_ = lv;

    DWORD pid = 0;
    GetWindowThreadProcessId(hLV_, &pid);
    hProc_ = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE, FALSE, pid);
    if (!hProc_) {
        Log(L"Attach: OpenProcess 失败 pid=%u err=%u", pid, GetLastError());
        hLV_ = nullptr;
        return false;
    }

    remoteLV_  = VirtualAllocEx(hProc_, nullptr, sizeof(LVITEMW) + 16, MEM_COMMIT, PAGE_READWRITE);
    remoteTxt_ = VirtualAllocEx(hProc_, nullptr, 1024, MEM_COMMIT, PAGE_READWRITE);
    remotePt_  = VirtualAllocEx(hProc_, nullptr, REMOTE_POINT_SIZE, MEM_COMMIT, PAGE_READWRITE);
    if (!remoteLV_ || !remoteTxt_ || !remotePt_) {
        Log(L"Attach: VirtualAllocEx 失败");
        Detach();
        return false;
    }
    Log(L"Attach: 成功 listview=%p pid=%u", (void*)hLV_, pid);
    return true;
}

void DesktopIcons::ReleaseRemote() {
    if (hProc_) {
        if (remoteLV_)  VirtualFreeEx(hProc_, remoteLV_, 0, MEM_RELEASE);
        if (remoteTxt_) VirtualFreeEx(hProc_, remoteTxt_, 0, MEM_RELEASE);
        if (remotePt_)  VirtualFreeEx(hProc_, remotePt_, 0, MEM_RELEASE);
    }
    remoteLV_ = remoteTxt_ = remotePt_ = nullptr;
}

void DesktopIcons::Detach() {
    ReleaseRemote();
    if (hProc_) { CloseHandle(hProc_); hProc_ = nullptr; }
    hLV_ = hDef_ = hProgman_ = nullptr;
    items_.clear();
}

std::wstring DesktopIcons::GetItemText(int index) {
    LVITEMW local;
    ZeroMemory(&local, sizeof(local));
    local.iItem      = index;
    local.iSubItem   = 0;
    local.mask       = LVIF_TEXT;
    local.pszText    = (LPWSTR)remoteTxt_;
    local.cchTextMax = 512;

    SIZE_T written = 0;
    if (!WriteProcessMemory(hProc_, remoteLV_, &local, sizeof(local), &written)) return L"";

    SendMessageW(hLV_, LVM_GETITEMTEXTW, (WPARAM)index, (LPARAM)remoteLV_);

    wchar_t buf[512];
    ZeroMemory(buf, sizeof(buf));
    SIZE_T rd = 0;
    ReadProcessMemory(hProc_, remoteTxt_, buf, sizeof(buf) - sizeof(wchar_t), &rd);
    buf[511] = 0;
    return std::wstring(buf);
}

bool DesktopIcons::Refresh() {
    items_.clear();
    if (!hLV_ || !hProc_) return false;

    int n = (int)SendMessageW(hLV_, LVM_GETITEMCOUNT, 0, 0);
    if (n <= 0) return true;
    items_.reserve((size_t)n);

    for (int i = 0; i < n; ++i) {
        DesktopItem it;
        it.index = i;
        it.name  = GetItemText(i);

        POINT zero = {0, 0};
        SIZE_T wr = 0;
        WriteProcessMemory(hProc_, remotePt_, &zero, sizeof(zero), &wr);
        SendMessageW(hLV_, LVM_GETITEMPOSITION, (WPARAM)i, (LPARAM)remotePt_);
        POINT p = {-1, -1};
        ReadProcessMemory(hProc_, remotePt_, &p, sizeof(p), &wr);
        it.pt = p;
        items_.push_back(it);
    }
    return true;
}

const DesktopItem* DesktopIcons::Find(const std::wstring& name) const {
    for (auto& it : items_) if (it.name == name) return &it;
    return nullptr;
}

std::vector<std::wstring> DesktopIcons::SelectedNames() {
    std::vector<std::wstring> out;
    if (!hLV_ || !hProc_) return out;
    // 拖动桌面图标时 shell 会先把它们置为选中，所以选中项就是"正在拖的东西"
    int i = (int)SendMessageW(hLV_, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
    int guard = 0;
    while (i >= 0 && guard++ < 500) {
        std::wstring t = GetItemText(i);
        if (!t.empty()) out.push_back(t);
        i = (int)SendMessageW(hLV_, LVM_GETNEXTITEM, (WPARAM)i, LVNI_SELECTED);
    }
    return out;
}

bool DesktopIcons::SetItemPos(int index, POINT pt) {
    if (!hLV_ || !hProc_) return false;
    SIZE_T wr = 0;
    if (!WriteProcessMemory(hProc_, remotePt_, &pt, sizeof(pt), &wr)) return false;
    LRESULT r = SendMessageW(hLV_, LVM_SETITEMPOSITION32, (WPARAM)index, (LPARAM)remotePt_);
    return r != 0;
}

bool DesktopIcons::ClientToScreenPt(POINT& pt) const {
    if (!hLV_) return false;
    return ClientToScreen(hLV_, &pt) != FALSE;
}

bool DesktopIcons::ScreenToClientPt(POINT& pt) const {
    if (!hLV_) return false;
    return ScreenToClient(hLV_, &pt) != FALSE;
}

RECT DesktopIcons::ClientRectOnScreen() const {
    RECT rc = {0, 0, 0, 0};
    if (!hLV_) return rc;
    GetClientRect(hLV_, &rc);
    POINT a = {rc.left, rc.top}, b = {rc.right, rc.bottom};
    ClientToScreen(hLV_, &a);
    ClientToScreen(hLV_, &b);
    RECT out = {a.x, a.y, b.x, b.y};
    return out;
}

void DesktopIcons::Redraw() const {
    if (hLV_) RedrawWindow(hLV_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

void DesktopIcons::SetRedraw(bool on) const {
    if (!hLV_) return;
    SendMessageW(hLV_, WM_SETREDRAW, on ? TRUE : FALSE, 0);
    if (on) RedrawWindow(hLV_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

// 桌面是否开启了“自动排列图标”（LVS_AUTOARRANGE）
// 开启时 ListView 会把图标强制吸附到网格点，写进去的坐标会被取整，
// 所以盒内落位必须先把目标坐标对齐到网格，否则视觉上就是“乱的”。
bool DesktopIcons::AutoArrange() const {
    if (!hLV_) return false;
    return (GetWindowLongW(hLV_, GWL_STYLE) & LVS_AUTOARRANGE) != 0;
}

// LVM_GETITEMSPACING：返回 LOWORD=cx, HIWORD=cy
// 这是桌面真正使用的图标格子尺寸（本机 75 x 99），SM_CYICONSPACING 只给 75，
// 用错会导致盒内纵向排布重叠、看起来“乱”。
bool DesktopIcons::GetItemSpacing(int& cx, int& cy) const {
    if (!hLV_) return false;
    DWORD r = (DWORD)SendMessageW(hLV_, LVM_GETITEMSPACING, FALSE, 0);
    cx = (int)LOWORD(r);
    cy = (int)HIWORD(r);
    return cx >= 24 && cy >= 24;
}
