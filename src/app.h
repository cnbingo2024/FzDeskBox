// app.h —— 应用上下文：模型 + 桌面同步 + 布局
#pragma once
#include "common.h"
#include "config.h"
#include "desktop_icons.h"
#include "overlay.h"
#include "icons.h"

// 盒子目录（%APPDATA%\FeiZhuoDeskBox\boxes\b<id>）；离屏渲染也会用到，故做成自由函数
std::wstring BoxDirPath(int boxId);
void         LoadNotesInto(AppConfig& cfg);
// 分类规则匹配（命令行 --sort 也用它，所以做成自由函数）
bool RuleMatchesPath(const std::wstring& rule, const std::wstring& path, const std::wstring& name);
// 按目录重填映射盒子的图标（离屏渲染/命令行也要用）
void FillMappedIcons(AppConfig& cfg);

// 盒内排序（GUI 与命令行共用）：0 名称 / 1 类型 / 2 修改时间 / 3 大小
void SortIconsInBox(Box& b, int mode);

class App {
public:
    static App& Get();

    bool Init(HINSTANCE hInst);
    void Shutdown();

    AppConfig&     Config() { return cfg_; }
    DesktopIcons&  Icons()  { return icons_; }
    Overlay&       Canvas() { return overlay_; }
    IconCache&     IconArt() { return iconCache_; }
    HWND           Host() const { return host_; }

    void SetHost(HWND h) { host_ = h; }

    // 模型操作
    Box* NewBox(POINT screenAt);
    Box* NewTextBox(POINT screenAt);   // 新建文字盒子（便签）
    Box* NewClock(POINT screenAt);     // 新建日历 / 时钟盒子
    void DeleteBox(int id);
    void ToggleCollapse(int id);
    void RenameBox(int id, const std::wstring& name);
    void ReturnBoxIcons(int id);       // 把盒内图标放回桌面
    void DetachAll();                  // 把所有盒子里的图标全部放回桌面（解散全部）
    void SetRule(int id, const std::wstring& rule);   // 设置盒子的分类规则
    int  SortDesktopByRules();         // 按规则把桌面图标搬进盒子，返回搬动个数
    // ---- 映射盒子（盒子 = 一个真实文件夹的内容）----
    bool RefreshMappedBox(Box& b, bool force = false);
    void SetBoxPath(int id, const std::wstring& path);
    void UnmapBox(int id);
    void BoxNavigate(int id, int delta);      // -1 后退，+1 前进
    void EnterMappedFolder(int id, int index);
    void ScrollBox(int id, int rows);          // 滚轮滚动盒内内容
    void BringToFront(int id);         // 盒子置于最上层（绘制/命中顺序最后）
    void SendToBack(int id);           // 盒子置于最下层
    void SetViewMode(int id, int view); // 0=图标视图 1=列表视图
    // ---- 图标大小 / 最近使用 / 排序 ----
    int  IconSizeIndex() const;        // 当前档位 0..3（小/中/大/特大）
    void ApplyIconSize();              // 按配置把 kCellW/kCellH/kIconSize 落地
    void SetIconSize(int idx);         // 切档位并重排所有盒子
    void NoteRecent(const std::wstring& path);         // 记一条"最近打开"
    void SortBoxIcons(int id, int mode);               // 0 名称 1 类型 2 时间 3 大小
    void SetAllView(int view);                         // 所有盒子统一切视图
    void ApplyThemeAll(int colorIdx);                  // 统一配色（全部盒子）
    void SetBoxGlass(int id, bool on);                 // 单个盒子切换毛玻璃外观
    void SetAllGlass(bool on);                         // 全部盒子切换毛玻璃外观
    void SnapToGuides(RECT& rc, int exceptId, int tol);// 拖盒子时对齐吸附（写 cfg.alignLines）
    void EnsureBoxesVisible();                        // 显示器变了把跑出屏幕的盒子拉回来
    void BackupDaily();                                // 每日备份，留最近 7 份
    int  AutoSortDesktop();                            // 自动整理：新文件按规则进盒，返回搬动数
    void GuardReleased(const std::wstring& name);      // 记"刚放回桌面"，自动整理 60s 内不碰
    std::map<std::wstring, DWORD> releaseGuard_;       // 文件名 -> 放回时刻
    // ---- 多标签 ----
    void SwitchTab(int id, int tab);
    void AddTabToBox(int id);
    void RemoveTabFromBox(int id, int tab);
    void RenameTab(int id, int tab, const std::wstring& name);
    void RevealIcon(int boxId, int index);  // 在资源管理器里定位这个文件
    void LayoutBox(Box& b, bool moveIcons);
    void FitHeight(Box& b);          // 手动把高度收成刚好装下图标
    void ArrangeAll();
    void SnapBox(Box& b);              // 松手后吸附工作区边缘
    void Save();
    void Repaint();

    // 盒内图标
    int  HitIconIndex(int boxId, POINT screenPt) const;
    bool OpenIcon(int boxId, int index);

    // 选中（像桌面一样单击选中）
    void SelectIcon(int boxId, int index, bool additive);
    void ClearSelection();

    // 把图标从盒子里拖出去：落在桌面 -> 放回桌面；落在别的盒子 -> 转移；同盒 -> 重排
    void DropIcon(int boxId, int index, POINT screenPt);
    // 多选批量拖动（拖的是选中集合时走这条）
    std::vector<int> MultiDragIndices(int boxId, int index) const;
    void DropIconMulti(int boxId, const std::vector<int>& idxs, POINT screenPt);

    // ---- 框选与键盘（v18）
    // 框选：把屏幕矩形和某盒各图标格子求交集，命中就选中（additive=按住 Ctrl 累加）
    void RubberSelect(int boxId, RECT screenRc, bool additive);
    void SelectAllInBox(int boxId);           // Ctrl+A
    void MoveSelection(int dx, int dy);       // 方向键：移动"当前焦点"图标
    void ReleaseSelectionToDesktop();         // Delete：选中一批一起放回桌面
    void RenameIconPath(int boxId, int index, const std::wstring& newPath);  // 重命名后更新记录的路径
    int  SelectionCount() const { return (int)cfg_.selIdx.size(); }

    // 开机自启（HKCU\...\Run）
    static bool ApplyAutoStart(bool on);
    static bool IsAutoStart();

    // 往盒子里添加文件/文件夹的桌面快捷方式（folder=true 时选目录）
    void AddShortcutToBox(int boxId, bool folder, HWND owner);

    // 桌面真图标"停车"（v5 已弃用：实测桌面不允许把图标挪出可见区域，
    // 会把坐标夹回第一格。现在改为把文件真正搬进盒子的文件夹）
    POINT ParkPos(int k) const;
    bool  IsParked(POINT clientPt) const;
    bool  ProbeParking();
    void  ParkAll();
    void  RestoreAll();
    void  RecoverParkedIcons();
    void  ParkingDirty() { parkDirty_ = true; }

    // ---- 盒内文件夹（v5 核心）：盒子 = 磁盘上一个真实目录，图标 = 目录里的文件
    std::wstring BoxDir(int boxId) const;
    static std::wstring DesktopDir();
    void LoadNotes();                        // 启动时把每个文字盒子的 note.txt 读进内存
    void SaveNote(int boxId);                // 把内存里的文字写回 note.txt
    void ReloadConfig();                     // 导入布局后用新配置整体重载
    bool AdoptIcon(Box& b, const std::wstring& srcPath, int insertAt = -1);  // 把桌面文件搬进盒子
    bool ReleaseIcon(Box& b, int index, POINT screenPt, bool copyOnly = false); // 把盒内文件搬回桌面（copyOnly=复制不退盒）
    void MigrateLegacyIcons();                                // v4 的“显示名”配置升级成路径
    void ReturnAllToDesktop();                                // 退出时把盒内文件全搬回桌面（记录保留）
    int returnFailCount_ = 0;                                 // 上次搬回失败数（退出时用来提醒用户文件在哪）
    void RestoreFromDesktop();                                // 启动时按记录把文件搬回对应盒子

    // 与资源管理器同步（认领拖进盒子的图标 / 清理失效图标）
    // force = true 时不要求图标"连续两拍位置不变"，松手后立刻判定（像往文件夹里丢文件）
    void SyncWithDesktop(bool force = false);
    void QuickSync();                 // 立即做一次强制同步
    void RequestQuickSync();          // 松手后 ~60ms 触发一次（等 shell 把图标位置写回去）

    // 拖放悬停：拖文件到盒子上时该盒子变成玻璃接收区，并预告"会放到第几格"
    void SetDropHover(int id, POINT screenPt = POINT{INT_MIN, INT_MIN});
    // 松手时立刻把桌面上选中的图标搬进盒子（0 延迟，不用等坐标刷新）
    bool DropSelectionInto(Box& b);

    // 拖拽期间临时打开"系统拖放接收"（窗口可命中、区域=盒子），松手后自动关
    void BeginDropMode();
    void EndDropModeSoon();

    // 定时器节拍
    void Tick();
    void EnsureAttached();

    volatile bool dragging = false;   // 交互层正在拖动盒子时暂停同步
    int  dropHover = 0;               // 正被拖入的盒子 id（0=无）
    int  dropHoverCell = -1;          // 预告会落在第几格（-1=未知）
    bool deskDragging = false;        // 桌面上正按着鼠标拖东西
    POINT deskDownPt = {0, 0};        // 桌面按下的位置
    bool dropArmed = false;           // 已经真的开始拖动（位移超过阈值）

private:
    int  CellIndexAt(const Box& b, POINT screenPt) const;   // 落点对应第几格

    AppConfig    cfg_;
    DesktopIcons icons_;
    Overlay      overlay_;
    IconCache    iconCache_;
    HWND         host_ = nullptr;

    std::map<std::wstring, POINT> lastPos_;
    std::map<std::wstring, int>   stableCnt_;
    std::map<std::wstring, POINT> parked_;      // 图标 -> 停车前的原始位置
    bool                          firstSync_ = true;
    bool                          autoArrange_ = false;
    bool                          parkOk_ = true;    // 桌面是否允许把图标挪到屏幕外
    bool                          parkDirty_ = false;
    DWORD                         quickSyncAt_ = 0;
    DWORD                         dropOffAt_ = 0;
};
