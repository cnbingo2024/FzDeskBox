// config.h —— 数据模型与配置持久化
#pragma once
#include "common.h"

// 一个桌面盒子
struct Box {    int          id      = 0;
    std::wstring name;                 // 标题
    RECT         rc      = {0,0,0,0};  // 屏幕坐标（虚拟屏空间）
    COLORREF     color   = RGB(0x2B, 0x2F, 0x38);
    int          alpha   = 212;        // 底色不透明度 0-255（图标由盒子自绘，需要足够不透明才清晰）
    bool         locked  = false;      // 锁定后不可拖动/改大小
    bool         collapsed = false;    // 卷起（只显示标题栏）
    int          view    = 0;          // 0=图标视图（大图标+两行文字） 1=列表视图（小图标+一行文字）
    int          kind    = 0;          // 0=图标盒子 1=文字盒子（便签） 2=日历/时钟盒子
    int          glass   = 0;          // 0=纯色盒子 1=毛玻璃（苹果那种半透明磨砂）
    std::wstring note;                 // 文字内容（运行时从 boxes\b<id>\note.txt 读，不写进配置）
    std::vector<std::wstring> icons;   // 当前标签页的图标显示名（单区盒子就是全部图标）
    // 分类规则：".pdf,.doc,报告" —— 以 . 开头按扩展名匹配，其余按名字关键词匹配
    std::wstring rule;
    // 映射盒子：绑定一个真实文件夹，盒子里显示该文件夹的内容（文件不搬家）
    // 空字符串 = 普通盒子（拖进来的文件真搬到 boxes\b<id>\）
    std::wstring path;
    // 运行期（不写配置）：访问过的文件夹和当前位置，用于后退 / 前进
    std::vector<std::wstring> hist;
    int histPos = -1;
    // 运行期：内容超出可视高度时的滚动行数（不写配置）
    int scroll = 0;
    // 运行期：拖文件悬停时临时展开的标记（离开或放下后自动收回）
    bool autoExpanded = false;

    bool IsMapped() const { return !path.empty(); }

    // ---- 多标签：tabNames 里有两个及以上标签才算多标签盒子 ----
    // icons 始终是"当前标签页"的列表；切页前先把 icons 刷回 tabIcons[activeTab]
    std::vector<std::wstring>              tabNames;
    std::vector<std::vector<std::wstring>> tabIcons;
    int activeTab = 0;

    bool IsText() const { return kind == 1; }
    bool IsClock() const { return kind == 2; }
    bool HasIcons() const { return kind == 0; }
    bool IsMulti() const { return tabNames.size() > 1; }
    int  TabCount() const { return (int)tabNames.size(); }

    // 把当前页的 icons 刷回标签数组（非多标签盒子什么也不做）
    void FlushTab() {
        if (IsMulti() && activeTab >= 0 && activeTab < (int)tabIcons.size())
            tabIcons[activeTab] = icons;
    }
    // 切到第 t 页（先刷回当前页）
    void LoadTab(int t) {
        if (!IsMulti() || t < 0 || t >= (int)tabIcons.size()) return;
        FlushTab();
        activeTab = t;
        icons = tabIcons[t];
    }
    // 新增一个空标签
    void AddTab(const std::wstring& n) {
        if (!IsMulti()) {
            // 从单区升级成多标签：原来的图标变成第一个标签
            FlushTab();
            tabNames.assign(1, n.empty() ? L"标签 1" : n);
            tabIcons.assign(1, icons);
            tabNames.push_back(L"标签 2");
            tabIcons.push_back({});
            activeTab = 1;
            icons.clear();
            return;
        }
        FlushTab();
        wchar_t buf[32];
        swprintf_s(buf, L"标签 %d", (int)tabNames.size() + 1);
        tabNames.push_back(buf);
        tabIcons.push_back({});
        activeTab = (int)tabNames.size() - 1;
        icons.clear();
    }
    // 删掉第 t 页（至少留一个；删光就退回单区）
    void RemoveTab(int t) {
        if (!IsMulti() || t < 0 || t >= (int)tabNames.size()) return;
        FlushTab();
        tabNames.erase(tabNames.begin() + t);
        tabIcons.erase(tabIcons.begin() + t);
        if (tabNames.size() <= 1) {
            // 只剩一个标签 → 退回普通单区盒子
            icons = tabNames.empty() ? std::vector<std::wstring>() : tabIcons[0];
            tabNames.clear();
            tabIcons.clear();
            activeTab = 0;
            return;
        }
        if (activeTab >= (int)tabNames.size()) activeTab = (int)tabNames.size() - 1;
        icons = tabIcons[activeTab];
    }

    RECT HeaderRect() const {
        RECT h = rc;
        h.bottom = h.top + kHeaderHeight;
        return h;
    }
    // 多标签时内容区上方给标签条让出的高度
    int TabStripH() const { return (IsMulti() && !collapsed) ? kTabStripH : 0; }
    // 第 i 个标签的屏幕矩形
    RECT TabRect(int i) const {
        RECT r = {0, 0, 0, 0};
        if (i < 0 || i >= (int)tabNames.size()) return r;
        int x = rc.left + kPadding;
        int w = TabWidth(i);
        for (int k = 0; k < i; ++k) x += TabWidth(k);
        r.left   = x;
        r.right  = x + w;
        r.top    = rc.top + kHeaderHeight + 2;
        r.bottom = r.top + kTabStripH - 6;
        return r;
    }
    int TabWidth(int i) const {
        if (i < 0 || i >= (int)tabNames.size()) return kTabMinW;
        int w = 24 + (int)tabNames[i].size() * 13;   // 中文按 13px 估宽，够用
        if (w < kTabMinW) w = kTabMinW;
        if (w > kTabMaxW) w = kTabMaxW;
        return w;
    }
    // 点在第几个标签上；不在标签条上返回 -1
    int TabIndexAt(POINT screen) const {
        if (!IsMulti()) return -1;
        RECT s = { rc.left, rc.top + kHeaderHeight, rc.right, rc.top + kHeaderHeight + kTabStripH };
        if (screen.x < s.left || screen.x >= s.right || screen.y < s.top || screen.y >= s.bottom) return -1;
        for (int i = 0; i < (int)tabNames.size(); ++i) {
            RECT t = TabRect(i);
            if (screen.x >= t.left && screen.x < t.right) return i;
        }
        return -1;
    }
    // 当前实际显示的区域（卷起时只有标题栏）
    RECT VisibleRect() const {
        if (!collapsed) return rc;
        RECT h = HeaderRect();
        return h;
    }
    // 图标可以摆放的内容区（屏幕坐标）
    RECT ContentRect(int pad) const {
        RECT r;
        r.left   = rc.left + pad;
        r.top    = rc.top + kHeaderHeight + pad + TabStripH();
        r.right  = rc.right - pad;
        r.bottom = rc.bottom - pad;
        return r;
    }
    // 图标区左上角的 y（内容区顶部）
    int ContentTop(int pad) const { return rc.top + kHeaderHeight + pad + TabStripH(); }
    // 标题栏右上角的折叠/展开按钮
    RECT CloseRect() const {
        RECT r;
        r.right  = rc.right - kCloseBtnPad;
        r.left   = r.right - kCloseBtn;
        r.top    = rc.top + (kHeaderHeight - kCloseBtn) / 2;
        r.bottom = r.top + kCloseBtn;
        return r;
    }
    // 内容区能排几列（图标由盒子自绘，用固定格子尺寸，紧凑贴边）
    bool IsList() const { return view == 1; }
    // 一格有多宽：列表视图就是整行宽，图标视图是固定格子宽
    int  CellWidth(int pad) const {
        if (!IsList()) return kCellW;
        int w = RectW(rc) - pad * 2;
        return w < 40 ? 40 : w;
    }
    // 一格有多高：列表视图一行 26px，图标视图 88px
    int  CellHeight(int pad) const { (void)pad; return IsList() ? kListRowH : kCellH; }
    int Cols(int pad) const {
        if (IsList()) return 1;
        int usable = RectW(rc) - pad * 2;
        return max(1, usable / kCellW);
    }
    // 第 i 个图标格子的屏幕矩形（左上角对齐内容区，行列紧排）
    RECT CellRect(int i, int pad) const {
        int cols = Cols(pad);
        if (cols < 1) cols = 1;
        int c = i % cols, r = i / cols;
        int cw = CellWidth(pad), ch = CellHeight(pad);
        RECT out;
        out.left   = rc.left + pad + c * cw;
        out.top    = ContentTop(pad) + (r - scroll) * ch;
        out.right  = out.left + cw;
        out.bottom = out.top + ch;
        return out;
    }
    // 可见区域能放几行
    int VisibleRows(int pad) const {
        int avail = RectH(rc) - (ContentTop(pad) - rc.top) - pad;
        int ch = CellHeight(pad);
        return ch > 0 ? max(0, avail / ch) : 0;
    }
    // 最多能滚几行（内容超出才有）
    int MaxScroll(int pad, int n) const {
        if (n <= 0) return 0;
        int cols = Cols(pad);
        int rows = (n + cols - 1) / cols;
        int vis = VisibleRows(pad);
        if (vis <= 0) return 0;
        return max(0, rows - vis);
    }
    // 把滚动值夹到合法范围
    void ClampScroll(int pad, int n) {
        int mx = MaxScroll(pad, n);
        if (scroll > mx) scroll = mx;
        if (scroll < 0) scroll = 0;
    }
    // 放下 n 个图标所需的高度
    int NeededHeight(int n, int pad) const {
        if (n <= 0) return kHeaderHeight + pad * 2 + TabStripH();
        int cols = Cols(pad);
        int rows = (n + cols - 1) / cols;
        return kHeaderHeight + pad * 2 + TabStripH() + rows * CellHeight(pad);
    }
};

// 退出时被搬回桌面的文件的"身份"（卷序列号 + 文件索引），
// 下次启动据此判断桌面上那个同名文件是不是当初搬出去的那一个，是才搬回盒子。
struct FileIdRec {
    unsigned vol = 0;
    unsigned hi  = 0;
    unsigned lo  = 0;
};

struct AppConfig {
    int  ver        = 3;        // 配置版本（v3：盒内图标由盒子自绘，底色需要不透明才清晰）
    std::vector<Box> boxes;
    std::map<std::wstring, FileIdRec> pending;   // 桌面路径 -> 文件身份
    int  cellW      = 78;       // 图标格宽（同时决定"图标大小"档位）
    int  cellH      = 88;
    int  iconSize   = 48;       // 图标绘制边长
    std::vector<std::wstring> recent;   // 最近打开过的文件（最多 10 条，最新的在前）
    // 运行期：拖盒子时的对齐辅助线（屏幕坐标，宽或高为 1px 的矩形）
    std::vector<RECT> alignLines;
    int  padding    = kPadding;
    bool visible    = true;     // 盒子整体显隐
    int  snapTol    = 24;       // 图标落进盒子时的吸附容差（像素）
    int  autostart  = 1;        // 随系统启动（默认开）
    int  autosort   = 0;        // 自动整理：桌面新出现的文件按分类规则自动进盒

    int  NextId() const {
        int m = 0;
        for (auto& b : boxes) if (b.id > m) m = b.id;
        return m + 1;
    }
    Box* Find(int id) {
        for (auto& b : boxes) if (b.id == id) return &b;
        return nullptr;
    }

    // ---- 运行期状态（不写进配置文件）----
    int  selBox = 0;                 // 当前有选中图标的盒子
    std::vector<int> selIdx;         // 选中的图标下标
    int  dragBox = 0;                // 正在拖动的图标
    int  dragIdx = -1;
    POINT dragPt = {0, 0};           // 拖动时图标跟随的屏幕坐标

    bool IsSelected(int boxId, int idx) const {
        if (selBox != boxId) return false;
        return std::find(selIdx.begin(), selIdx.end(), idx) != selIdx.end();
    }
    void ClearSelection() { selBox = 0; selIdx.clear(); }
    // 运行期：内容区框选（橡皮筋），rubberRc 为屏幕坐标
    bool rubber = false;
    RECT rubberRc = { 0, 0, 0, 0 };
};

std::wstring ConfigDir();          // %APPDATA%\DeskBox
std::wstring ConfigPath();         // 配置文件全路径

bool LoadConfig(AppConfig& cfg);
bool SaveConfig(const AppConfig& cfg);

// 初始化系统相关的默认值（图标间距等）
void InitSystemMetrics(AppConfig& cfg);
