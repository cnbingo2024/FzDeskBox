// app.cpp —— 应用逻辑实现（v3：盒内图标由盒子自绘，桌面真图标移到屏幕外"停车"）
#include "app.h"
#include <shlobj.h>
#include <shlwapi.h>
#include <commdlg.h>

static App* g_app = nullptr;

App& App::Get() {
    static App inst;
    return inst;
}

// ---------------------------------------------------------------- 停车位坐标（v5 弃用）
// v4 的做法是把桌面真图标挪到虚拟屏左侧很远处。实测 Win11 的桌面
// SysListView32 不接受屏幕外坐标（会夹回第一格），所以 v5 放弃这条路，
// 改成把文件真正搬进盒子目录。这两个函数只为兼容旧调用点保留。
POINT App::ParkPos(int k) const {
    (void)k;
    return POINT{0, 0};
}

bool App::IsParked(POINT) const {
    return false;
}

bool App::Init(HINSTANCE hInst) {
    g_app = this;

    LoadConfig(cfg_);
    InitSystemMetrics(cfg_);
    ApplyIconSize();          // 全局格子/图标尺寸生效
    // 上次退出时搬回桌面的文件，按记录搬回各自的盒子
    RestoreFromDesktop();
    LoadNotes();
    FillMappedIcons(cfg_);    // 映射盒子：按绑定的文件夹填图标
    EnsureBoxesVisible();     // 上次在副屏、现在副屏没了，把盒子拉回来

    if (!icons_.Attach()) {
        Log(L"Init: 桌面图标层未就绪，稍后重试");
    } else {
        overlay_.SetModel(&cfg_);
        overlay_.SetIcons(&iconCache_);
        if (!overlay_.Create(icons_.DefView(), icons_.ListView())) {
            Log(L"Init: 叠加层创建失败");
        }
        icons_.Refresh();
        Log(L"桌面图标数=%d", (int)icons_.Items().size());

        int cx = 0, cy = 0;
        if (icons_.GetItemSpacing(cx, cy)) Log(L"ListView 图标格子 = %d x %d（盒子用自己档位）", cx, cy);
        autoArrange_ = icons_.AutoArrange();
        Log(L"桌面自动排列图标 = %d", (int)autoArrange_);

        // v5：把 v4 配置里的"桌面显示名"升级成文件路径，并把文件搬进盒子目录
        MigrateLegacyIcons();
        icons_.Refresh();
        Save();
    }
    overlay_.SetModel(&cfg_);
    overlay_.SetIcons(&iconCache_);
    return true;
}

// ================= v5：盒子 = 磁盘上一个真实文件夹 =================
// 为什么要换方案：实测（Win11 2560x1440）桌面 SysListView32 只接受
// 落在可见范围内的坐标，写 -2400 这种屏幕外坐标会被夹回第一格 (13,2)。
// 所以"把桌面图标停到屏幕外"在本机根本行不通，盒内自绘 + 桌面真图标
// 就会同时出现两份。改成把文件真正搬进盒子目录，桌面自然就没有了。

std::wstring App::DesktopDir() {
    // 真实桌面（系统设定的那个）
    wchar_t real[MAX_PATH] = {0};
    bool hasReal = SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, real)) &&
                   real[0] != 0;

    // 自测用：把"桌面目录"指到临时文件夹，避免动到真实桌面
    wchar_t ov[MAX_PATH] = {0};
    if (GetEnvironmentVariableW(L"FEIZHUO_DESKBOX_DESKTOP", ov, MAX_PATH) && ov[0]) {
        // v21 修正：这个临时目录可能已经被删了（自测清理、或者别人把环境变量留在系统里）。
        // 以前这里直接返回它，退出时"搬回桌面"全部 err=3 失败，用户的文件就卡在盒子里出不来。
        // 现在只要目录不存在就退回真实桌面，宁可放回桌面也绝不让文件挪不出去。
        if (GetFileAttributesW(ov) != INVALID_FILE_ATTRIBUTES) return ov;
        Log(L"环境变量指定的桌面目录 %ls 不存在，改用真实桌面 %ls", ov, hasReal ? real : L"(无)");
        return hasReal ? std::wstring(real) : std::wstring();
    }
    if (hasReal) return real;
    return std::wstring();
}

std::wstring BoxDirPath(int boxId) {
    // 盒子目录跟着配置文件走：自测时 FEIZHUO_DESKBOX_CFG 指到临时目录，
    // 盒子目录也就落在临时目录里，不会碰真实的 boxes
    std::wstring base;
    std::wstring cfgFile = ConfigPath();
    size_t slash = cfgFile.find_last_of(L"\\/");
    if (slash != std::wstring::npos) base = cfgFile.substr(0, slash);
    if (base.empty()) base = ConfigDir();
    if (base.empty()) return std::wstring();
    wchar_t sub[64];
    swprintf_s(sub, L"%ls\\boxes\\b%d", base.c_str(), boxId);
    SHCreateDirectoryExW(nullptr, sub, nullptr);
    return sub;
}

std::wstring App::BoxDir(int boxId) const { return BoxDirPath(boxId); }

// ---------------------------------------------------------------- 文字盒子（便签）
// 文字不写进配置文件（多行文本会毁掉 ini 结构），放在盒子目录里的 note.txt
static std::wstring NotePath(const std::wstring& boxDir) {
    if (boxDir.empty()) return std::wstring();
    return boxDir + L"\\note.txt";
}

// 把每个文字盒子的 note.txt 读进内存（主程序与离屏渲染共用）
void LoadNotesInto(AppConfig& cfg) {
    for (auto& b : cfg.boxes) {
        b.note.clear();
        if (!b.IsText()) continue;
        std::wstring p = NotePath(BoxDirPath(b.id));
        if (p.empty()) continue;
        FILE* f = _wfopen(p.c_str(), L"rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long len = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (len > 0 && len < 1024 * 1024) {
            std::string raw((size_t)len, '\0');
            fread(&raw[0], 1, (size_t)len, f);
            if (raw.size() >= 3 && (unsigned char)raw[0] == 0xEF &&
                (unsigned char)raw[1] == 0xBB && (unsigned char)raw[2] == 0xBF)
                raw = raw.substr(3);
            b.note = Utf8ToW(raw);
        }
        fclose(f);
    }
}

void App::LoadNotes() { LoadNotesInto(cfg_); }

void App::SaveNote(int boxId) {
    Box* b = cfg_.Find(boxId);
    if (!b || !b->IsText()) return;
    std::wstring p = NotePath(BoxDir(boxId));
    if (p.empty()) return;
    std::string u = WToUtf8(b->note);
    FILE* f = _wfopen(p.c_str(), L"wb");
    if (!f) { Log(L"文字盒子 %d 保存失败 err=%u", boxId, GetLastError()); return; }
    fwrite(u.data(), 1, u.size(), f);
    fclose(f);
    Log(L"文字盒子 %d 已保存 %d 字节", boxId, (int)u.size());
}

// ---------------------------------------------------------------- 图标大小 / 最近使用 / 排序
// 四档格子尺寸：小 / 中 / 大 / 特大（宽, 高, 图标边长），100% 缩放下的设计值
static const int kB_SizePresets[4][3] = {
    { 66,  76, 40 },
    { 78,  88, 48 },
    { 92, 104, 62 },
    {108, 122, 76 },
};
// 实际生效值：按当前界面缩放放大（150% 屏上图标才不会显得小）
static void PresetSize(int idx, int out[3]) {
    if (idx < 0) idx = 0;
    if (idx > 3) idx = 3;
    out[0] = S(kB_SizePresets[idx][0]);
    out[1] = S(kB_SizePresets[idx][1]);
    out[2] = S(kB_SizePresets[idx][2]);
}

int App::IconSizeIndex() const {
    int best = 0, bestd = 1 << 30;
    for (int i = 0; i < 4; ++i) {
        int d = abs(cfg_.cellW - S(kB_SizePresets[i][0]));
        if (d < bestd) { bestd = d; best = i; }
    }
    return best;
}

void App::ApplyIconSize() {
    // 配置里的 cellW/cellH/iconSize 可能来自旧版本或手改，按档位就近归一
    int idx = IconSizeIndex();
    int ps[3];
    PresetSize(idx, ps);
    cfg_.cellW   = ps[0];
    cfg_.cellH   = ps[1];
    cfg_.iconSize = ps[2];
    kCellW    = cfg_.cellW;
    kCellH    = cfg_.cellH;
    kIconSize = cfg_.iconSize;
}

void App::SetIconSize(int idx) {
    if (idx < 0 || idx > 3) return;
    int ps[3];
    PresetSize(idx, ps);
    cfg_.cellW    = ps[0];
    cfg_.cellH    = ps[1];
    cfg_.iconSize = ps[2];
    kCellW    = cfg_.cellW;
    kCellH    = cfg_.cellH;
    kIconSize = cfg_.iconSize;
    for (auto& b : cfg_.boxes) {
        b.scroll = 0;
        LayoutBox(b, false);
    }
    Save();
    overlay_.Paint(true);
    Log(L"图标大小切到档位 %d（格子 %dx%d，图标 %d）", idx, kCellW, kCellH, kIconSize);
}

// 记录"最近打开"，最多留 10 条，最新的在最前
void App::NoteRecent(const std::wstring& path) {
    if (path.empty()) return;
    auto& v = cfg_.recent;
    for (size_t i = 0; i < v.size(); ++i) {
        if (_wcsicmp(v[i].c_str(), path.c_str()) == 0) { v.erase(v.begin() + i); break; }
    }
    v.insert(v.begin(), path);
    if (v.size() > 10) v.resize(10);
    Save();
}

// 盒内排序：0=名称 1=类型(扩展名) 2=修改时间(新在前) 3=大小(大在前)
// GUI 与命令行共用这一份实现
void SortIconsInBox(Box& b, int mode) {
    if (!b.HasIcons()) return;
    auto& v = b.icons;
    auto full = [&](const std::wstring& p) {
        wchar_t buf[MAX_PATH * 2];
        if (b.IsMapped()) PathCombineW(buf, b.path.c_str(), p.c_str());
        else              PathCombineW(buf, BoxDirPath(b.id).c_str(), PathFindFileNameW(p.c_str()));
        return std::wstring(buf);
    };
    auto keyName = [](const std::wstring& p) { return std::wstring(PathFindFileNameW(p.c_str())); };
    auto keyExt  = [](const std::wstring& p) {
        std::wstring n = PathFindFileNameW(p.c_str());
        size_t d = n.find_last_of(L'.');
        return (d == std::wstring::npos) ? std::wstring(L"") : n.substr(d);
    };
    // 文件夹永远排前面（映射盒子里更符合直觉）
    auto isDir = [&](const std::wstring& p) {
        DWORD a = GetFileAttributesW(full(p).c_str());
        return (a != INVALID_FILE_ATTRIBUTES) && (a & FILE_ATTRIBUTE_DIRECTORY);
    };
    std::stable_sort(v.begin(), v.end(), [&](const std::wstring& a, const std::wstring& c) {
        bool da = isDir(a), dc = isDir(c);
        if (da != dc) return da;
        int r = 0;
        if (mode == 1) {
            r = StrCmpLogicalW(keyExt(a).c_str(), keyExt(c).c_str());
            if (r == 0) r = StrCmpLogicalW(keyName(a).c_str(), keyName(c).c_str());
        } else if (mode == 2) {
            WIN32_FILE_ATTRIBUTE_DATA fa = {}, fc = {};
            GetFileAttributesExW(full(a).c_str(), GetFileExInfoStandard, &fa);
            GetFileAttributesExW(full(c).c_str(), GetFileExInfoStandard, &fc);
            r = CompareFileTime(&fc.ftLastWriteTime, &fa.ftLastWriteTime);  // 新的在前
            if (r == 0) r = StrCmpLogicalW(keyName(a).c_str(), keyName(c).c_str());
        } else if (mode == 3) {
            WIN32_FILE_ATTRIBUTE_DATA fa = {}, fc = {};
            GetFileAttributesExW(full(a).c_str(), GetFileExInfoStandard, &fa);
            GetFileAttributesExW(full(c).c_str(), GetFileExInfoStandard, &fc);
            ULONGLONG sa = ((ULONGLONG)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
            ULONGLONG sc = ((ULONGLONG)fc.nFileSizeHigh << 32) | fc.nFileSizeLow;
            if (sa != sc) return sa > sc;                                   // 大的在前
            r = StrCmpLogicalW(keyName(a).c_str(), keyName(c).c_str());
        } else {
            r = StrCmpLogicalW(keyName(a).c_str(), keyName(c).c_str());
        }
        return r < 0;
    });
}

void App::SortBoxIcons(int id, int mode) {
    Box* b = cfg_.Find(id);
    if (!b) return;
    SortIconsInBox(*b, mode);
    b->scroll = 0;
    LayoutBox(*b, false);
    Save();
    overlay_.Paint(true);
    Log(L"盒子 %d 按方式 %d 排序完成，共 %d 项", id, mode, (int)b->icons.size());
}

// 一次把某套配色套到所有盒子（Coodesker 的"皮肤"用统一配色 + 透明度替代）
void App::SetBoxGlass(int id, bool on) {
    Box* b = cfg_.Find(id);
    if (!b) return;
    b->glass = on ? 1 : 0;
    Save();
    overlay_.Paint(true);
    Log(L"盒子 %d 毛玻璃外观: %ls", id, on ? L"开" : L"关");
}

void App::SetAllGlass(bool on) {
    for (auto& b : cfg_.boxes) b.glass = on ? 1 : 0;
    Save();
    overlay_.Paint(true);
    Log(L"全部盒子毛玻璃外观: %ls", on ? L"开" : L"关");
}
void App::ApplyThemeAll(int colorIdx) {
    if (colorIdx < 0 || colorIdx >= kThemeColorCount) return;
    for (auto& b : cfg_.boxes) b.color = kThemeColors[colorIdx].rgb;
    Save();
    overlay_.Paint(true);
    Log(L"统一配色: %ls", kThemeColors[colorIdx].name);
}

// 每日自动备份：配置目录下 backups\deskbox-YYYYMMDD.cfg，只留最近 7 份
void App::BackupDaily() {
    // 备份目录跟配置文件走（自测时 FEIZHUO_DESKBOX_CFG 指到临时目录，备份也落在那里）
    std::wstring base;
    std::wstring cfgFile = ConfigPath();
    size_t slash = cfgFile.find_last_of(L"\\/");
    if (slash != std::wstring::npos) base = cfgFile.substr(0, slash);
    if (base.empty()) base = ConfigDir();
    if (base.empty()) return;
    std::wstring dir = base + L"\\backups";
    CreateDirectoryW(dir.c_str(), nullptr);
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t name[64];
    swprintf_s(name, L"\\deskbox-%04d%02d%02d.cfg", st.wYear, st.wMonth, st.wDay);
    std::wstring dst = dir + name;
    if (GetFileAttributesW(dst.c_str()) != INVALID_FILE_ATTRIBUTES) return;   // 今天已有
    std::wstring src = ConfigPath();
    if (CopyFileW(src.c_str(), dst.c_str(), TRUE)) Log(L"每日备份: %ls", name + 1);

    // 只保留最近 7 份（文件名按日期排序，删最老的）
    std::vector<std::wstring> all;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\deskbox-*.cfg").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do { all.push_back(fd.cFileName); } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(all.begin(), all.end());
    for (int i = 0; i + 7 < (int)all.size(); ++i)
        DeleteFileW((dir + L"\\" + all[i]).c_str());
}

// 自动整理：桌面新出现的文件按"盒子顺序 + 分类规则"搬进盒子（跳过刚放回桌面的）
int App::AutoSortDesktop() {
    std::wstring desk = DesktopDir();
    if (desk.empty()) return 0;
    bool anyRule = false;
    for (auto& b : cfg_.boxes) if (b.HasIcons() && !b.IsMapped() && !b.rule.empty()) { anyRule = true; break; }
    if (!anyRule) return 0;

    DWORD now = GetTickCount();
    int moved = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((desk + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;
        std::wstring nm = fd.cFileName;
        if (_wcsicmp(nm.c_str(), L"desktop.ini") == 0) continue;
        std::wstring full = desk + L"\\" + nm;
        // 刚被用户放回桌面的（60 秒内）不再自动收走，否则像跟人抢文件
        auto it = releaseGuard_.find(nm);
        if (it != releaseGuard_.end() && now - it->second < 60000) continue;
        // 已在某个盒子里登记的跳过
        bool known = false;
        for (auto& b : cfg_.boxes)
            for (auto& ic : b.icons)
                if (_wcsicmp(PathFindFileNameW(ic.c_str()), nm.c_str()) == 0) { known = true; break; }
        if (known) continue;

        for (auto& b : cfg_.boxes) {
            if (!b.HasIcons() || b.IsMapped() || b.rule.empty()) continue;
            if (!RuleMatchesPath(b.rule, full, nm)) continue;
            wchar_t buf[MAX_PATH * 2];
            PathCombineW(buf, BoxDir(b.id).c_str(), nm.c_str());
            if (!MoveFileExW(full.c_str(), buf, MOVEFILE_COPY_ALLOWED)) break;
            b.icons.push_back(buf);
            b.scroll = 0;
            LayoutBox(b, false);
            ++moved;
            Log(L"自动整理: %ls -> 盒子 %d", nm.c_str(), b.id);
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return moved;
}

// 记录"刚放回桌面"的图标，自动整理 60 秒内不碰它
void App::GuardReleased(const std::wstring& name) {
    releaseGuard_[PathFindFileNameW(name.c_str())] = GetTickCount();
}


// 某个矩形所在显示器的工作区（多显示器时各屏不同；取不到就退回主屏工作区）
static RECT WorkAreaFor(const RECT& rc) {
    RECT out{};
    HMONITOR mon = MonitorFromRect(&rc, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    if (mon && GetMonitorInfoW(mon, &mi)) {
        out = mi.rcWork;
        return out;
    }
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &out, 0);
    return out;
}

// 拖盒子时的对齐吸附：和别的盒子左/右/中/上/下对齐，容差 tol 内自动贴齐并记下辅助线
void App::SnapToGuides(RECT& rc, int exceptId, int tol) {
    cfg_.alignLines.clear();
    // 按住 Alt 临时关掉吸附（想精确摆放时用）
    if (GetKeyState(VK_MENU) & 0x8000) return;
    int w = RectW(rc), h = RectH(rc);
    int bestDx = tol + 1, bestX = 0;          // 命中的目标 x 线、需要的位移
    int bestDy = tol + 1, bestY = 0;
    int lineXTop = rc.top, lineXBot = rc.bottom;
    int lineYLeft = rc.left, lineYRight = rc.right;

    auto considerX = [&](int target, const RECT* other) {
        int d = target - rc.left;
        if (abs(d) <= tol && abs(d) < abs(bestDx)) {
            bestDx = d; bestX = target;
            lineXTop = other ? min(rc.top, other->top) : rc.top;
            lineXBot = other ? max(rc.bottom, other->bottom) : rc.bottom;
        }
        d = target - rc.right;
        if (abs(d) <= tol && abs(d) < abs(bestDx)) {
            bestDx = d; bestX = target;
            lineXTop = other ? min(rc.top, other->top) : rc.top;
            lineXBot = other ? max(rc.bottom, other->bottom) : rc.bottom;
        }
        d = target - (rc.left + w / 2);
        if (abs(d) <= tol && abs(d) < abs(bestDx)) {
            bestDx = d; bestX = target;
            lineXTop = other ? min(rc.top, other->top) : rc.top;
            lineXBot = other ? max(rc.bottom, other->bottom) : rc.bottom;
        }
    };
    auto considerY = [&](int target, const RECT* other) {
        int d = target - rc.top;
        if (abs(d) <= tol && abs(d) < abs(bestDy)) {
            bestDy = d; bestY = target;
            lineYLeft  = other ? min(rc.left, other->left) : rc.left;
            lineYRight = other ? max(rc.right, other->right) : rc.right;
        }
        d = target - rc.bottom;
        if (abs(d) <= tol && abs(d) < abs(bestDy)) {
            bestDy = d; bestY = target;
            lineYLeft  = other ? min(rc.left, other->left) : rc.left;
            lineYRight = other ? max(rc.right, other->right) : rc.right;
        }
    };

    for (auto& o : cfg_.boxes) {
        if (o.id == exceptId) continue;
        RECT orc = o.collapsed ? o.HeaderRect() : o.rc;
        int omx = orc.left + RectW(orc) / 2;
        considerX(orc.left, &orc);
        considerX(orc.right, &orc);
        considerX(omx, &orc);
        considerY(orc.top, &orc);
        considerY(orc.bottom, &orc);
    }
    // 屏幕工作区也作为对齐基准
    RECT wa = WorkAreaFor(rc);
    considerX(wa.left, nullptr);
    considerX(wa.right, nullptr);
    considerY(wa.top, nullptr);
    considerY(wa.bottom, nullptr);

    if (abs(bestDx) <= tol) {
        rc.left += bestDx; rc.right += bestDx;
        cfg_.alignLines.push_back(RECT{bestX, lineXTop - 12, bestX + 1, lineXBot + 12});
    }
    if (abs(bestDy) <= tol) {
        rc.top += bestDy; rc.bottom += bestDy;
        cfg_.alignLines.push_back(RECT{lineYLeft - 12, bestY, lineYRight + 12, bestY + 1});
    }
    (void)h;
    if (!cfg_.alignLines.empty()) {
        Log(L"对齐吸附: 位移 (%d,%d)，辅助线 %d 条", (abs(bestDx) <= tol ? bestDx : 0),
            (abs(bestDy) <= tol ? bestDy : 0), (int)cfg_.alignLines.size());
    }
}

// 显示器变了 / 启动时：把跑到屏幕外的盒子挪回主显示器工作区，别让用户"找不着盒子"
void App::EnsureBoxesVisible() {
    int changed = 0;
    for (auto& b : cfg_.boxes) {
        RECT wa = WorkAreaFor(b.rc);
        bool inside = (b.rc.left < wa.right && b.rc.right > wa.left &&
                       b.rc.top < wa.bottom && b.rc.bottom > wa.top);
        if (inside) continue;
        int w = RectW(b.rc), h = RectH(b.rc);
        int x = wa.left + 40 + changed * 28;
        int y = wa.top + 40 + changed * 28;
        if (x + w > wa.right)  x = wa.right - w - 20;
        if (y + h > wa.bottom) y = wa.bottom - h - 20;
        if (x < wa.left) x = wa.left + 10;
        if (y < wa.top)  y = wa.top + 10;
        b.rc = RECT{x, y, x + w, y + h};
        ++changed;
        Log(L"盒子 %d 原来在屏幕外，已挪到 (%d,%d)", b.id, x, y);
    }
    if (changed) {
        Save();
        overlay_.Paint(true);
    }
}

// 一次性把所有盒子切成图标视图 / 列表视图
void App::SetAllView(int view) {
    for (auto& b : cfg_.boxes) {
        if (!b.HasIcons()) continue;
        b.view = view;
        b.scroll = 0;
        LayoutBox(b, false);
    }
    Save();
    overlay_.Paint(true);
}


// 导入布局后整体重载
void App::ReloadConfig() {
    cfg_ = AppConfig();
    LoadConfig(cfg_);
    InitSystemMetrics(cfg_);
    ApplyIconSize();
    LoadNotesInto(cfg_);
    FillMappedIcons(cfg_);
    Save();
    iconCache_.Invalidate();
    iconCache_.DropDesktopMap();
    icons_.Refresh();
    overlay_.Paint(true);
    Log(L"配置已按导入的布局重载，共 %d 个盒子", (int)cfg_.boxes.size());
}


// 目标目录里重名时自动加 " (2)"
static std::wstring UniquePath(const std::wstring& dir, const std::wstring& fullPath) {    const wchar_t* f = PathFindFileNameW(fullPath.c_str());
    std::wstring base = (f && *f) ? f : L"item";
    std::wstring stem = base, ext;
    size_t dot = base.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) { stem = base.substr(0, dot); ext = base.substr(dot); }

    std::wstring cand = dir + L"\\" + base;
    if (GetFileAttributesW(cand.c_str()) == INVALID_FILE_ATTRIBUTES) return cand;
    for (int i = 2; i < 200; ++i) {
        wchar_t num[32];
        swprintf_s(num, L" (%d)", i);
        cand = dir + L"\\" + stem + num + ext;
        if (GetFileAttributesW(cand.c_str()) == INVALID_FILE_ATTRIBUTES) return cand;
    }
    return dir + L"\\" + base;
}

static bool IsVirtual(const std::wstring& p) {
    return p.size() > 2 && p[0] == L':' && p[1] == L':';
}

// 取一个文件的"身份"：卷序列号 + 文件索引。同一分区内 MoveFile 不会改变它，
// 所以退出时记下来，下次启动就能确认桌面那个同名文件到底是不是我们搬出去的那一个。
static bool FileIdOf(const std::wstring& path, FileIdRec& out) {
    HANDLE h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION fi;
    ZeroMemory(&fi, sizeof(fi));
    bool ok = GetFileInformationByHandle(h, &fi) != 0;
    CloseHandle(h);
    if (!ok) return false;
    out.vol = fi.dwVolumeSerialNumber;
    out.hi  = fi.nFileIndexHigh;
    out.lo  = fi.nFileIndexLow;
    return true;
}

// 把桌面上的文件搬进盒子目录
// 是否运行在"自测用的假桌面"模式（FEIZHUO_DESKBOX_DESKTOP 与真实桌面不一致）。
// 自测绝不能搬用户的真实文件：这种模式下认领一律拒绝。
static bool TestDesktopMode() {
    wchar_t ov[MAX_PATH] = {0};
    if (!(GetEnvironmentVariableW(L"FEIZHUO_DESKBOX_DESKTOP", ov, MAX_PATH) && ov[0])) return false;
    wchar_t real[MAX_PATH] = {0};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, real))) return true;
    return _wcsicmp(ov, real) != 0;
}

bool App::AdoptIcon(Box& b, const std::wstring& srcPath, int insertAt) {
    if (srcPath.empty()) return false;
    if (IsVirtual(srcPath)) {
        Log(L"认领: %ls 是系统虚拟项（不是文件），不能搬", srcPath.c_str());
        return false;
    }
    if (TestDesktopMode()) {
        // 盒子的"桌面"是临时目录，但桌面上看到的图标是真实桌面 —— 一旦认领就会搬走用户的真文件
        Log(L"自测模式：拒绝把桌面文件搬进盒子（%ls）", srcPath.c_str());
        return false;
    }
    std::wstring dir = b.IsMapped() ? b.path : BoxDir(b.id);
    if (dir.empty()) return false;

    std::wstring dst = UniquePath(dir, srcPath);
    // 先按"原位置"把图标取出来：有些快捷方式（商店应用、目标已移动的）
    // 换到别的目录就解析不出图标，会显示成白纸。搬完把这张图接力到新路径。
    iconCache_.Get(srcPath);
    iconCache_.DisplayName(srcPath);

    if (!MoveFileExW(srcPath.c_str(), dst.c_str(),
                     MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING)) {
        Log(L"认领失败: %ls -> %ls (err=%lu)", srcPath.c_str(), dst.c_str(), GetLastError());
        return false;
    }
    // insertAt >= 0 时插到指定格子（拖拽时已经预告了落点），否则追加到末尾
    if (insertAt < 0 || insertAt > (int)b.icons.size()) b.icons.push_back(dst);
    else b.icons.insert(b.icons.begin() + insertAt, dst);
    iconCache_.DropDesktopMap();      // 桌面少了这个文件，显示名映射要重建
    iconCache_.TakeCache(srcPath, dst);
    Log(L"认领: 文件已搬进盒子 %d -> %ls", b.id, dst.c_str());
    return true;
}

// 把盒内文件搬回桌面（桌面目录），并把它挪到鼠标松手的位置
bool App::ReleaseIcon(Box& b, int index, POINT screenPt, bool copyOnly) {
    if (index < 0 || index >= (int)b.icons.size()) return false;
    std::wstring src = b.icons[index];

    if (IsVirtual(src)) {                       // 虚拟项没有文件，直接移出列表
        b.icons.erase(b.icons.begin() + index);
        return true;
    }
    std::wstring desk = DesktopDir();
    if (desk.empty()) return false;

    std::wstring dst = UniquePath(desk, src);
    BOOL okMove = copyOnly
        ? (CopyFileW(src.c_str(), dst.c_str(), FALSE) ? TRUE : FALSE)
        : MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_COPY_ALLOWED);
    if (!okMove) {
        Log(L"放回桌面失败: %ls (err=%lu)", src.c_str(), GetLastError());
        return false;
    }
    if (!copyOnly) b.icons.erase(b.icons.begin() + index);   // 复制：原文件留在盒子里
    GuardReleased(dst);                         // 60 秒内别被"自动整理"又收走
    iconCache_.DropDesktopMap();
    iconCache_.TakeCache(src, dst);
    icons_.Refresh();

    if (screenPt.x > -100000) {                 // screenPt 有效才挪位置
        const DesktopItem* di = icons_.Find(iconCache_.DisplayName(dst));
        if (di) {
            POINT p = { screenPt.x - cfg_.cellW / 2, screenPt.y - cfg_.cellH / 2 };
            icons_.ScreenToClientPt(p);
            icons_.SetItemPos(di->index, p);
            icons_.Redraw();
        }
    }
    Log(L"放回桌面: %ls", dst.c_str());
    return true;
}

// v4 的配置里 icon= 存的是"桌面显示名"，v5 需要文件路径；
// 顺便把这些文件从桌面搬进盒子目录
void App::MigrateLegacyIcons() {
    for (auto& b : cfg_.boxes) {
        std::vector<std::wstring> names, paths;
        for (auto& p : b.icons) {
            bool isPath = (p.find(L"\\") != std::wstring::npos) || IsVirtual(p);
            (isPath ? paths : names).push_back(p);
        }
        if (names.empty()) continue;

        b.icons = paths;
        int ok = 0;
        for (auto& nm : names) {
            std::wstring src = iconCache_.PathOfDesktopName(nm);
            if (src.empty()) {
                Log(L"迁移: \"%ls\" 已不在桌面，跳过", nm.c_str());
                continue;
            }
            if (AdoptIcon(b, src)) ++ok;
            else b.icons.push_back(src);        // 搬不动就按桌面原路径显示
        }
        Log(L"迁移: 盒子 %d 的 %d 个旧图标，搬进 %d 个", b.id, (int)names.size(), ok);
    }
    Save();
}

// ---- 以下是 v4 的"停车"接口，保留空实现避免调用点报错 ----
bool  App::ProbeParking() { return true; }
void  App::ParkAll() {}
void  App::RestoreAll() {}
void  App::RecoverParkedIcons() {}

// 退出前：把盒子里的文件全部搬回桌面，但**记录保留**。
// 盒子只是"整理"，关掉程序后桌面要和用户放进去之前一样；
// 下次启动再由 RestoreFromDesktop() 按记录搬回各自的盒子。
void App::ReturnAllToDesktop() {
    std::wstring desk = DesktopDir();
    if (desk.empty()) {
        Log(L"退出: 拿不到桌面目录，跳过搬回");
        return;
    }
    int n = 0, fail = 0;
    cfg_.pending.clear();                     // 重新记一遍，旧的作废
    for (auto& b : cfg_.boxes) {
        for (auto& p : b.icons) {
            if (IsVirtual(p)) continue;
            if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
            std::wstring dst = UniquePath(desk, p);
            if (dst == p) continue;                 // 本来就在桌面
            if (MoveFileExW(p.c_str(), dst.c_str(), MOVEFILE_COPY_ALLOWED)) {
                FileIdRec idr;
                if (FileIdOf(dst, idr)) cfg_.pending[dst] = idr;  // 记下"这是我搬出去的"
                p = dst;                            // 记下桌面位置，下次开机按它搬回来
                ++n;
            } else {
                ++fail;
                Log(L"退出搬回失败: %ls err=%lu", p.c_str(), GetLastError());
            }
        }
    }
    Log(L"退出: %d 个文件搬回桌面（失败 %d），记录保留", n, fail);
    returnFailCount_ = fail;
    if (fail > 0 && g_showDialogs) {
        // v21：以前只写日志，用户看不到，就会以为"文件没了"。
        // 现在明确告诉他在哪：文件还在盒子目录里，没被删除。
        std::wstring base = BoxDirPath(0);                 // ...\boxes\b0 -> 去掉 b0 就是盒子根目录
        if (base.size() > 2) base.resize(base.size() - 2);
        std::wstring msg = L"有 " + std::to_wstring(fail) + L" 个文件没能搬回桌面。\n\n"
                           L"它们仍在盒子目录里，没有被删除：\n" + base + L"\n\n桌面目录：\n" + desk;
        MessageBoxW(nullptr, msg.c_str(), L"桌面盒子 - 退出提醒",
                    MB_ICONWARNING | MB_OK);
    }
}

// 启动时：把上次退出时搬回桌面的文件，按记录搬回各自的盒子。
// 只认"文件身份"一致的：用户自己新建的同名文件、替换掉的文件都不会被误搬。
void App::RestoreFromDesktop() {
    std::wstring desk = DesktopDir();
    int ok = 0, miss = 0, skip = 0;
    // 老配置（v6.2 之前没有文件身份记录）：只能按同名认领，一次
    const bool legacy = cfg_.pending.empty();
    for (auto& b : cfg_.boxes) {
        std::wstring dir = BoxDir(b.id);
        if (dir.empty()) continue;
        for (size_t i = 0; i < b.icons.size();) {
            std::wstring p = b.icons[i];
            if (IsVirtual(p)) { ++i; continue; }

            size_t slash = p.find_last_of(L"\\/");
            std::wstring parent = (slash == std::wstring::npos) ? std::wstring() : p.substr(0, slash);
            bool inBox = !parent.empty() && lstrcmpiW(parent.c_str(), dir.c_str()) == 0;
            if (inBox && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) { ++i; continue; }

            // 候选源：记录里的路径；找不到再按文件名去桌面找
            std::vector<std::wstring> cands;
            if (!inBox) cands.push_back(p);
            const wchar_t* f = PathFindFileNameW(p.c_str());
            if (desk.empty() || !f || !*f) { ++miss; ++i; continue; }
            cands.push_back(desk + L"\\" + f);

            bool moved = false;
            for (auto& src : cands) {
                if (GetFileAttributesW(src.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
                auto pit = cfg_.pending.find(src);
                if (legacy) {
                    // 老配置没有身份记录，按同名搬一次
                    std::wstring dst = UniquePath(dir, src);
                    if (MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_COPY_ALLOWED)) {
                        b.icons[i] = dst;
                        ++ok;
                        moved = true;
                    }
                    break;
                }
                if (pit == cfg_.pending.end()) { skip = 1; continue; }   // 不是我们搬出去的
                FileIdRec now;
                if (!FileIdOf(src, now)) continue;
                if (now.vol != pit->second.vol || now.hi != pit->second.hi || now.lo != pit->second.lo) {
                    // 同名但已被用户改过/换过，不搬，忘掉这条
                    cfg_.pending.erase(pit);
                    skip = 1;
                    continue;
                }
                std::wstring dst = UniquePath(dir, src);
                if (MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_COPY_ALLOWED)) {
                    b.icons[i] = dst;
                    cfg_.pending.erase(pit);
                    ++ok;
                    moved = true;
                } else {
                    Log(L"归位失败: %ls err=%lu", src.c_str(), GetLastError());
                }
                break;
            }
            if (moved) { ++i; continue; }

            // 文件已经不在了（或已被用户换成别的东西）—— 这条记录没意义了，清掉
            Log(L"归位: 放弃 \"%ls\"（文件已不存在或被替换）", p.c_str());
            b.icons.erase(b.icons.begin() + i);
            ++miss;
        }
    }
    if (ok || miss) Log(L"归位: %d 个文件回到盒子，%d 个已失效", ok, miss);
    if (ok || miss) Save();
}

void App::Shutdown() {
    // 退出就把文件还回桌面，不能让他们"消失"
    ReturnAllToDesktop();
    Save();
    overlay_.Destroy();
    icons_.Detach();
}

void App::Save() {
    for (auto& b : cfg_.boxes) b.FlushTab();   // 多标签：保存前把当前页刷回标签数组
    SaveConfig(cfg_);
    // 每天第一次保存时留一份备份（backups\deskbox-YYYYMMDD.cfg，留 7 份）
    static int lastBackupDay = -1;
    SYSTEMTIME st;
    GetLocalTime(&st);
    int day = st.wYear * 10000 + st.wMonth * 100 + st.wDay;
    if (day != lastBackupDay) {
        lastBackupDay = day;
        BackupDaily();
    }
}

// ---------------------------------------------------------------- 分类规则
static std::wstring LowerW(const std::wstring& s) {
    std::wstring o = s;
    for (auto& c : o) c = (wchar_t)towlower(c);
    return o;
}

// 规则串 -> 词条：逗号、分号、顿号、竖线、空格都算分隔
static std::vector<std::wstring> SplitRule(const std::wstring& rule) {
    std::vector<std::wstring> toks;
    std::wstring cur;
    for (size_t i = 0; i <= rule.size(); ++i) {
        wchar_t c = (i < rule.size()) ? rule[i] : L',';
        bool sep = (c == L',' || c == L';' || c == L'|' || c == L' ' || c == L'\t' ||
                    c == 0x3001 /*、*/ || c == 0xFF0C /*，*/ || c == 0xFF1B /*；*/);
        if (sep) {
            if (!cur.empty()) { toks.push_back(cur); cur.clear(); }
        } else cur.push_back(c);
    }
    return toks;
}

// 一条规则是否命中这个文件：".pdf" 比扩展名，"报告" 比名字里是否含这个词
bool RuleMatchesPath(const std::wstring& rule, const std::wstring& path, const std::wstring& name) {
    if (rule.empty()) return false;
    std::wstring ext;
    size_t dot = path.find_last_of(L'.');
    size_t sep = path.find_last_of(L"\\/");
    if (dot != std::wstring::npos && (sep == std::wstring::npos || dot > sep))
        ext = LowerW(path.substr(dot));
    std::wstring lname = LowerW(name);

    for (auto& t0 : SplitRule(rule)) {
        std::wstring t = LowerW(t0);
        if (t.empty()) continue;
        if (t[0] == L'.') {
            if (ext == t) return true;
        } else if (lname.find(t) != std::wstring::npos) {
            return true;
        }
    }
    return false;
}

void App::SetRule(int id, const std::wstring& rule) {
    Box* b = cfg_.Find(id);
    if (!b) return;
    b->rule = rule;
    Save();
    overlay_.Paint(true);
    Log(L"盒子 %d 分类规则 = \"%ls\"", id, rule.c_str());
}

// 把桌面上的图标按规则搬进各自的盒子。返回搬动的个数。
int App::SortDesktopByRules() {
    bool any = false;
    for (auto& b : cfg_.boxes) if (!b.rule.empty()) { any = true; break; }
    if (!any) { Log(L"按规则整理：一个盒子都没设规则，什么也没做"); return 0; }

    // 候选文件：桌面连得上就用真实图标列表（含虚拟项的判断），
    // 连不上（命令行 / explorer 未就绪）就直接扫桌面目录
    struct Cand { std::wstring path, name; };
    std::vector<Cand> cands;
    if (icons_.Ready() && icons_.Refresh()) {
        for (auto& it : icons_.Items()) {
            std::wstring src = iconCache_.PathOfDesktopName(it.name);
            if (src.empty() || IsVirtual(src)) continue;
            cands.push_back({src, it.name});
        }
    } else {
        std::wstring desk = DesktopDir();
        if (desk.empty()) { Log(L"按规则整理：取不到桌面目录"); return 0; }
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((desk + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) { Log(L"按规则整理：桌面目录读不了"); return 0; }
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (fd.cFileName[0] == L'.') continue;
            std::wstring nm = fd.cFileName;
            size_t dot = nm.find_last_of(L'.');
            if (dot != std::wstring::npos && dot > 0) nm = nm.substr(0, dot);
            cands.push_back({desk + L"\\" + fd.cFileName, nm});
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    int moved = 0;
    // 先算好归属再搬：一边遍历一边搬会打乱正在遍历的列表
    std::vector<std::pair<int, std::wstring>> plan;   // 盒子 id + 文件路径
    for (auto& c : cands) {
        for (auto& b : cfg_.boxes) {
            if (b.IsText() || b.rule.empty()) continue;
            if (RuleMatchesPath(b.rule, c.path, c.name)) { plan.push_back({b.id, c.path}); break; }
        }
    }
    for (auto& p : plan) {
        Box* b = cfg_.Find(p.first);
        if (!b) continue;
        if (AdoptIcon(*b, p.second)) {
            if (!b->collapsed) LayoutBox(*b, false);
            ++moved;
            Log(L"按规则整理：\"%ls\" -> 盒子 %d", p.second.c_str(), b->id);
        }
    }
    icons_.Refresh();
    Save();
    iconCache_.DropDesktopMap();
    overlay_.Paint(true);
    Log(L"按规则整理完成，共搬动 %d 个文件", moved);
    return moved;
}

// ---------------------------------------------------------------- 映射盒子
// 盒子里显示的就是这个文件夹的内容：文件不搬家，文件夹变了盒子跟着变

// 扫一个文件夹：文件夹排前面，其余按资源管理器那套规则排序
static void ScanFolder(const std::wstring& path, std::vector<std::wstring>& out) {
    out.clear();
    if (path.empty()) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((path + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (lstrcmpW(fd.cFileName, L".") == 0 || lstrcmpW(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) continue;
        if (lstrcmpiW(fd.cFileName, L"desktop.ini") == 0) continue;
        out.push_back(path + L"\\" + fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);

    std::sort(out.begin(), out.end(), [](const std::wstring& a, const std::wstring& b2) {
        bool da = (GetFileAttributesW(a.c_str()) & FILE_ATTRIBUTE_DIRECTORY) != 0;
        bool db = (GetFileAttributesW(b2.c_str()) & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (da != db) return da;
        return StrCmpLogicalW(a.c_str(), b2.c_str()) < 0;
    });
}

// 把所有映射盒子的 icons 按目录重新填一遍（主程序、离屏渲染、命令行都用它）
void FillMappedIcons(AppConfig& cfg) {
    for (auto& b : cfg.boxes) {
        if (!b.IsMapped()) continue;
        ScanFolder(b.path, b.icons);
    }
}

bool App::RefreshMappedBox(Box& b, bool force) {
    if (!b.IsMapped() || b.collapsed) return false;
    std::vector<std::wstring> found;
    ScanFolder(b.path, found);
    if (found.empty() && GetFileAttributesW(b.path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        Log(L"映射盒子 %d：文件夹读不到 %ls", b.id, b.path.c_str());
        return false;
    }
    if (!force && found == b.icons) return false;
    b.icons = found;
    if (!b.collapsed) LayoutBox(b, false);
    Log(L"映射盒子 %d 刷新：%ls 里有 %d 项", b.id, b.path.c_str(), (int)found.size());
    return true;
}

void App::SetBoxPath(int id, const std::wstring& path) {
    Box* b = cfg_.Find(id);
    if (!b) return;
    if (b->IsText()) return;
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES ||
        !(GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_DIRECTORY)) {
        Log(L"映射失败：%ls 不是可访问的文件夹", path.c_str());
        return;
    }
    b->path = path;
    b->hist.assign(1, path);
    b->histPos = 0;
    b->icons.clear();
    cfg_.ClearSelection();
    RefreshMappedBox(*b, true);
    Save();
    overlay_.Paint(true);
    Log(L"盒子 %d 已映射到 %ls", id, path.c_str());
}

void App::UnmapBox(int id) {
    Box* b = cfg_.Find(id);
    if (!b || !b->IsMapped()) return;
    Log(L"盒子 %d 取消映射 %ls", id, b->path.c_str());
    b->path.clear();
    b->hist.clear();
    b->histPos = -1;
    b->icons.clear();
    cfg_.ClearSelection();
    Save();
    overlay_.Paint(true);
}

// 后退 / 前进：在访问过的文件夹之间切换
void App::BoxNavigate(int id, int delta) {
    Box* b = cfg_.Find(id);
    if (!b || !b->IsMapped()) return;
    int np = b->histPos + delta;
    if (np < 0 || np >= (int)b->hist.size()) return;
    b->histPos = np;
    b->path = b->hist[np];
    b->icons.clear();
    cfg_.ClearSelection();
    RefreshMappedBox(*b, true);
    Save();
    overlay_.Paint(true);
    Log(L"盒子 %d 导航到 %ls", id, b->path.c_str());
}

// 在映射盒子里双击文件夹 → 进入该文件夹（记进历史，可以后退）
void App::EnterMappedFolder(int id, int index) {
    Box* b = cfg_.Find(id);
    if (!b || !b->IsMapped()) return;
    if (index < 0 || index >= (int)b->icons.size()) return;
    std::wstring p = b->icons[index];
    if (!(GetFileAttributesW(p.c_str()) & FILE_ATTRIBUTE_DIRECTORY)) return;

    b->hist.resize(b->histPos + 1);
    b->hist.push_back(p);
    b->histPos = (int)b->hist.size() - 1;
    b->path = p;
    b->icons.clear();
    cfg_.ClearSelection();
    RefreshMappedBox(*b, true);
    Save();
    overlay_.Paint(true);
    Log(L"盒子 %d 进入 %ls", id, p.c_str());
}

// 滚轮滚动盒内内容（只在内容超出可视高度时有效）
void App::ScrollBox(int id, int rows) {
    Box* b = cfg_.Find(id);
    if (!b || b->collapsed) return;
    int before = b->scroll;
    b->scroll += rows;
    b->ClampScroll(cfg_.padding, (int)b->icons.size());
    if (b->scroll != before) overlay_.Paint(true);
}

// ---------------------------------------------------------------- 多标签
void App::SwitchTab(int id, int tab) {
    Box* b = cfg_.Find(id);
    if (!b || !b->IsMulti() || tab < 0 || tab >= b->TabCount()) return;
    if (tab == b->activeTab) return;
    b->LoadTab(tab);
    cfg_.ClearSelection();
    Save();
    overlay_.Paint(true);
    Log(L"盒子 %d 切到标签 %d（%ls），%d 个图标", id, tab, b->tabNames[tab].c_str(), (int)b->icons.size());
}

void App::AddTabToBox(int id) {
    Box* b = cfg_.Find(id);
    if (!b || b->IsText()) return;
    b->AddTab(std::wstring());
    cfg_.ClearSelection();
    Save();
    overlay_.Paint(true);
    Log(L"盒子 %d 新增标签，共 %d 个", id, b->TabCount());
}

void App::RemoveTabFromBox(int id, int tab) {
    Box* b = cfg_.Find(id);
    if (!b || !b->IsMulti() || tab < 0 || tab >= b->TabCount()) return;
    // 标签里的文件不丢：先把这一页的文件搬回桌面，再删标签
    b->LoadTab(tab);
    for (int i = (int)b->icons.size() - 1; i >= 0; --i)
        ReleaseIcon(*b, i, POINT{-200000, -200000});
    b->icons.clear();
    b->FlushTab();
    b->RemoveTab(tab);
    icons_.Refresh();
    cfg_.ClearSelection();
    Save();
    iconCache_.DropDesktopMap();
    overlay_.Paint(true);
    Log(L"盒子 %d 删除标签 %d，剩 %d 个标签", id, tab, b->TabCount());
}

void App::RenameTab(int id, int tab, const std::wstring& name) {
    Box* b = cfg_.Find(id);
    if (!b || tab < 0 || tab >= b->TabCount() || name.empty()) return;
    b->tabNames[tab] = name;
    Save();
    overlay_.Paint(true);
}

void App::Repaint() {
    overlay_.Invalidate();
}

void App::EnsureAttached() {
    bool need = !icons_.Ready() || !IsWindow(icons_.ListView());
    if (!need) return;

    Log(L"EnsureAttached: 重新连接桌面");
    icons_.Detach();
    iconCache_.DropDesktopMap();
    if (!icons_.Attach()) return;

    overlay_.Destroy();
    overlay_.SetModel(&cfg_);
    overlay_.SetIcons(&iconCache_);
    if (overlay_.Create(icons_.DefView(), icons_.ListView())) {
        overlay_.Paint(true);
    }
    parkDirty_ = true;    // explorer 重启后图标位置会恢复，需要重新停车
}

Box* App::NewBox(POINT screenAt) {
    RECT vs;
    vs.left   = GetSystemMetrics(SM_XVIRTUALSCREEN);
    vs.top    = GetSystemMetrics(SM_YVIRTUALSCREEN);
    vs.right  = vs.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    vs.bottom = vs.top  + GetSystemMetrics(SM_CYVIRTUALSCREEN);

    RECT work = vs;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    if (work.right  <= work.left) work = vs;
    if (work.bottom <= work.top)  work = vs;

    static int cascade = 0;
    int offset = (cascade++ % 6) * 26;

    RECT rc;
    rc.left   = screenAt.x + offset;
    rc.top    = screenAt.y + offset;
    rc.right  = rc.left + kDefaultBoxW;
    rc.bottom = rc.top  + kDefaultBoxH;

    if (rc.right  > vs.right)    OffsetRect(&rc, vs.right - rc.right, 0);
    if (rc.bottom > work.bottom) OffsetRect(&rc, 0, work.bottom - rc.bottom);
    if (rc.left   < vs.left)     { rc.left = vs.left; rc.right  = rc.left + kDefaultBoxW; }
    if (rc.top    < vs.top)      { rc.top  = vs.top;  rc.bottom = rc.top  + kDefaultBoxH; }
    ClampRect(rc);

    Box b;
    b.id    = cfg_.NextId();
    b.rc    = rc;
    b.color = kThemeColors[(b.id - 1) % kThemeColorCount].rgb;
    wchar_t nm[32];
    swprintf_s(nm, L"盒子 %d", b.id);
    b.name = nm;

    cfg_.boxes.push_back(b);
    Save();
    overlay_.Paint(true);
    Log(L"新建盒子 id=%d rect=(%d,%d) %dx%d", b.id,
        (int)rc.left, (int)rc.top, RectW(rc), RectH(rc));
    return &cfg_.boxes.back();
}

// 新建日历 / 时钟盒子
Box* App::NewClock(POINT screenAt) {
    Box* b = NewBox(screenAt);
    if (!b) return nullptr;
    b->kind = 2;
    b->name = L"今天";
    b->rc.right  = b->rc.left + 260;
    b->rc.bottom = b->rc.top  + 170;
    Save();
    overlay_.Paint(true);
    Log(L"新建日历盒子 id=%d", b->id);
    return b;
}

// 新建文字盒子（便签）：一个带标题的方框，里面只放文字，没有图标
Box* App::NewTextBox(POINT screenAt) {
    Box* b = NewBox(screenAt);
    if (!b) return nullptr;
    b->kind  = 1;
    b->name  = L"便签";
    b->view  = 0;
    b->note  = L"双击这里编辑文字\nCtrl+Enter 保存，Esc 取消";
    // 便签默认窄一点、矮一点，看着像个便条
    b->rc.right  = b->rc.left + 300;
    b->rc.bottom = b->rc.top  + 220;
    SaveNote(b->id);
    Save();
    overlay_.Paint(true);
    Log(L"新建文字盒子 id=%d", b->id);
    return b;
}

void App::DeleteBox(int id) {    for (auto it = cfg_.boxes.begin(); it != cfg_.boxes.end(); ++it) {
        if (it->id != id) continue;

        // 映射盒子的文件本来就属于那个文件夹，删盒子不能把人家文件搬走
        if (it->IsMapped()) {
            Log(L"删除映射盒子 %d（映射到 %ls），不动文件", id, it->path.c_str());
            cfg_.boxes.erase(it);
            Save();
            iconCache_.DropDesktopMap();
            overlay_.Paint(true);
            return;
        }

        // 盒子删了，里面的文件必须搬回桌面，否则就"消失"在 AppData 里
        std::wstring dir = BoxDir(it->id);
        int n = (int)it->icons.size(), k = 0;
        int ntabs = it->IsMulti() ? it->TabCount() : 1;
        for (int t = 0; t < ntabs; ++t) {
            if (it->IsMulti()) it->LoadTab(t);
            for (int i = (int)it->icons.size() - 1; i >= 0; --i) {
                if (ReleaseIcon(*it, i, POINT{-200000, -200000})) ++k;
            }
            it->icons.clear();
            if (it->IsMulti()) it->FlushTab();
        }
        it->icons.clear();
        if (!dir.empty()) {
            std::wstring np = NotePath(dir);
            if (!np.empty()) DeleteFileW(np.c_str());
            RemoveDirectoryW(dir.c_str());   // 空目录才删得掉
        }
        Log(L"删除盒子 %d，%d 个文件已搬回桌面", id, k);

        cfg_.boxes.erase(it);
        break;
    }
    Save();
    iconCache_.DropDesktopMap();
    overlay_.Paint(true);
}

void App::ToggleCollapse(int id) {
    Box* b = cfg_.Find(id);
    if (!b) return;
    b->collapsed = !b->collapsed;
    Save();
    overlay_.Paint(true);
    Log(L"盒子 %d 折叠=%d", id, (int)b->collapsed);
}

void App::RenameBox(int id, const std::wstring& name) {
    Box* b = cfg_.Find(id);
    if (!b || name.empty()) return;
    b->name = name;
    Save();
    overlay_.Paint(true);
    Log(L"盒子 %d 重命名为 \"%ls\"", id, name.c_str());
}

// 把盒内文件全部搬回桌面
void App::ReturnBoxIcons(int id) {
    Box* b = cfg_.Find(id);
    if (!b) return;
    // 映射盒子里的文件属于那个文件夹，不是搬进 AppData 的，不能还回桌面
    if (b->IsMapped()) {
        Log(L"盒子 %d 是映射盒子，分离不做任何文件操作", id);
        return;
    }
    int k = 0;
    // 多标签：每一页的文件都要放回桌面
    int ntabs = b->IsMulti() ? b->TabCount() : 1;
    for (int t = 0; t < ntabs; ++t) {
        if (b->IsMulti()) b->LoadTab(t);
        for (int i = (int)b->icons.size() - 1; i >= 0; --i) {   // 倒序删，索引不漂移
            if (ReleaseIcon(*b, i, POINT{-200000, -200000})) ++k;
        }
        b->icons.clear();
        if (b->IsMulti()) b->FlushTab();
    }
    icons_.Refresh();
    b->icons.clear();
    LayoutBox(*b, false);
    Save();
    iconCache_.DropDesktopMap();
    overlay_.Paint(true);
    Log(L"盒子 %d 的 %d 个文件已搬回桌面", id, k);
}

// 把所有盒子里的图标一次性放回桌面（"全部分离"）
void App::DetachAll() {
    int total = 0;
    for (auto& b : cfg_.boxes) {
        if (b.IsMapped()) continue;         // 映射盒子的文件不归我们管
        int k = 0;
        int ntabs = b.IsMulti() ? b.TabCount() : 1;
        for (int t = 0; t < ntabs; ++t) {
            if (b.IsMulti()) b.LoadTab(t);
            for (int i = (int)b.icons.size() - 1; i >= 0; --i)
                if (ReleaseIcon(b, i, POINT{-200000, -200000})) ++k;
            b.icons.clear();
            if (b.IsMulti()) b.FlushTab();
        }
        if (!b.collapsed) LayoutBox(b, false);
        total += k;
    }
    icons_.Refresh();
    Save();
    iconCache_.DropDesktopMap();
    overlay_.Paint(true);
    Log(L"全部分离：%d 个文件已放回桌面", total);
}

// 盒子层级：绘制顺序 = 配置里的顺序，越靠后越在上层（命中测试也是从后往前）
void App::BringToFront(int id) {
    for (size_t i = 0; i < cfg_.boxes.size(); ++i) {
        if (cfg_.boxes[i].id != id) continue;
        if (i + 1 == cfg_.boxes.size()) return;
        Box tmp = cfg_.boxes[i];
        cfg_.boxes.erase(cfg_.boxes.begin() + i);
        cfg_.boxes.push_back(tmp);
        break;
    }
    Save();
    overlay_.Paint(true);
    Log(L"盒子 %d 置于顶层（顺序 %d）", id, (int)cfg_.boxes.size());
}

void App::SendToBack(int id) {
    for (size_t i = 0; i < cfg_.boxes.size(); ++i) {
        if (cfg_.boxes[i].id != id) continue;
        if (i == 0) return;
        Box tmp = cfg_.boxes[i];
        cfg_.boxes.erase(cfg_.boxes.begin() + i);
        cfg_.boxes.insert(cfg_.boxes.begin(), tmp);
        break;
    }
    Save();
    overlay_.Paint(true);
    Log(L"盒子 %d 置于底层", id);
}

// 切换图标视图 / 列表视图；切换后按新格子重新贴合高度，免得留一大片空白
void App::SetViewMode(int id, int view) {
    Box* b = cfg_.Find(id);
    if (!b) return;
    b->view = (view == 1) ? 1 : 0;
    if (!b->collapsed) {
        int need = b->NeededHeight((int)b->icons.size(), cfg_.padding);
        if (need < kHeaderHeight + cfg_.padding * 2) need = kHeaderHeight + cfg_.padding * 2;
        // 列表视图每行只有 26px，原来按大图标撑开的高度要收回去，否则一片空白
        if (b->view == 1) b->rc.bottom = b->rc.top + need;
        else if (RectH(b->rc) < need) b->rc.bottom = b->rc.top + need;
    }
    Save();
    overlay_.Paint(true);
    Log(L"盒子 %d 视图=%ls", id, b->view ? L"列表" : L"图标");
}

// 在资源管理器里选中这个文件（"打开文件所在位置"）
void App::RevealIcon(int boxId, int index) {
    Box* b = cfg_.Find(boxId);
    if (!b || index < 0 || index >= (int)b->icons.size()) return;
    std::wstring p = b->icons[index];
    if (IsVirtual(p)) return;

    std::wstring args = L"/select,\"" + p + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    Log(L"定位文件: %ls", p.c_str());
}

void App::LayoutBox(Box& b, bool /*moveIcons*/) {
    if (b.collapsed) return;
    int need = b.NeededHeight((int)b.icons.size(), cfg_.padding);
    if (need < kHeaderHeight + cfg_.padding * 2)
        need = kHeaderHeight + cfg_.padding * 2;
    // 只增高不收缩：用户手动拉高/拉矮的尺寸要保住，绝不自动弹回
    if (RectH(b.rc) < need) {
        b.rc.bottom = b.rc.top + need;
        Log(L"盒子 %d 自动增高到 %d", b.id, need);
    }
    b.ClampScroll(cfg_.padding, (int)b.icons.size());
}

// 手动"高度贴合图标"（右键菜单）：把多余空白收掉
void App::FitHeight(Box& b) {
    if (b.collapsed) return;
    int need = b.NeededHeight((int)b.icons.size(), cfg_.padding);
    if (need < kHeaderHeight + cfg_.padding * 2)
        need = kHeaderHeight + cfg_.padding * 2;
    b.rc.bottom = b.rc.top + need;
    Log(L"盒子 %d 高度贴合到 %d", b.id, need);
}

void App::ArrangeAll() {
    for (auto& b : cfg_.boxes) LayoutBox(b, false);
    Save();
    overlay_.Paint(true);
}

// 松手后吸附到屏幕（工作区）边缘；离边留一点缝隙看着才舒服
void App::SnapBox(Box& b) {
    RECT wa = {0, 0, 0, 0};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    if (RectW(wa) <= 0 || RectH(wa) <= 0) return;

    const int gap = kSnapGap;
    int w = RectW(b.rc), h = RectH(b.rc);
    int x = b.rc.left, y = b.rc.top;
    bool snapped = false;

    if (abs(x - wa.left) <= kEdgeSnap)                { x = wa.left + gap;            snapped = true; }
    else if (abs((x + w) - wa.right) <= kEdgeSnap)    { x = wa.right - gap - w;       snapped = true; }
    if (abs(y - wa.top) <= kEdgeSnap)                 { y = wa.top + gap;             snapped = true; }
    else if (abs((y + h) - wa.bottom) <= kEdgeSnap)   { y = wa.bottom - gap - h;      snapped = true; }

    if (snapped) {
        b.rc.left = x; b.rc.top = y;
        b.rc.right = x + w; b.rc.bottom = y + h;
    }
}

int App::HitIconIndex(int boxId, POINT pt) const {
    const Box* b = nullptr;
    for (auto& x : cfg_.boxes) if (x.id == boxId) { b = &x; break; }
    if (!b || b->collapsed) return -1;
    RECT content = b->ContentRect(cfg_.padding);
    if (!PtInRect2(content, pt)) return -1;      // 滚出可视区的不算
    for (size_t i = 0; i < b->icons.size(); ++i) {
        RECT c = b->CellRect((int)i, cfg_.padding);
        if (PtInRect2(c, pt)) return (int)i;
    }
    return -1;
}

bool App::OpenIcon(int boxId, int index) {
    Box* b = cfg_.Find(boxId);
    if (!b || index < 0 || index >= (int)b->icons.size()) return false;
    // 记进"最近使用"：映射盒子的图标要带上文件夹前缀才能再次打开
    std::wstring item = b->icons[index];
    if (b->IsMapped() && PathIsRelativeW(item.c_str())) {
        wchar_t buf[MAX_PATH * 2];
        PathCombineW(buf, b->path.c_str(), item.c_str());
        item = buf;
    }
    NoteRecent(item);
    return iconCache_.Launch(b->icons[index]);
}

// ---------------------------------------------------------------- 选中
void App::SelectIcon(int boxId, int index, bool additive) {
    Box* b = cfg_.Find(boxId);
    if (!b || index < 0 || index >= (int)b->icons.size()) return;

    if (!additive) {
        cfg_.selBox = boxId;
        cfg_.selIdx.clear();
    } else if (cfg_.selBox != boxId) {
        cfg_.selBox = boxId;
        cfg_.selIdx.clear();
    }
    auto it = std::find(cfg_.selIdx.begin(), cfg_.selIdx.end(), index);
    if (it != cfg_.selIdx.end()) {
        if (additive) cfg_.selIdx.erase(it);      // Ctrl 再点一次 = 取消选中
    } else {
        cfg_.selIdx.push_back(index);
    }
    if (cfg_.selIdx.empty()) cfg_.selBox = 0;
    overlay_.Paint(true);
}

void App::ClearSelection() {
    if (cfg_.selBox == 0 && cfg_.selIdx.empty() && !cfg_.rubber) return;
    cfg_.ClearSelection();
    cfg_.rubber = false;
    overlay_.Paint(true);
}

// ---------------------------------------------------------------- 框选（v18）
// 把屏幕矩形和各图标格子求交集；命中即选中。和资源管理器的框选一样：
// 只要碰到格子就算选中，不必整格包住。
void App::RubberSelect(int boxId, RECT screenRc, bool additive) {
    Box* b = cfg_.Find(boxId);
    if (!b || b->IsText() || b->IsMapped() || b->collapsed) return;

    if (!additive || cfg_.selBox != boxId) {
        cfg_.selBox = boxId;
        cfg_.selIdx.clear();
    }
    RECT cr = b->ContentRect(cfg_.padding);
    RECT r;
    r.left   = max(screenRc.left, cr.left);
    r.top    = max(screenRc.top, cr.top);
    r.right  = min(screenRc.right, cr.right);
    r.bottom = min(screenRc.bottom, cr.bottom);
    if (r.right <= r.left) r.right = r.left + 1;
    if (r.bottom <= r.top) r.bottom = r.top + 1;

    int n = (int)b->icons.size();
    for (int i = 0; i < n; ++i) {
        RECT cell = b->CellRect(i, cfg_.padding);
        if (cell.bottom <= cr.top || cell.top >= cr.bottom) continue;   // 滚出可视区的格子不参与
        RECT its;
        if (!IntersectRect(&its, &cell, &r)) continue;
        if (std::find(cfg_.selIdx.begin(), cfg_.selIdx.end(), i) == cfg_.selIdx.end())
            cfg_.selIdx.push_back(i);
    }
    std::sort(cfg_.selIdx.begin(), cfg_.selIdx.end());
    if (cfg_.selIdx.empty()) cfg_.selBox = 0;
}

// 重命名：磁盘上已经改好了，这里只把配置里的路径换掉并重排
void App::RenameIconPath(int boxId, int index, const std::wstring& newPath) {
    Box* b = cfg_.Find(boxId);
    if (!b || index < 0 || index >= (int)b->icons.size()) return;
    b->icons[index] = newPath;
    LayoutBox(*b, false);
    Save();
    icons_.Refresh();
    overlay_.Paint(true);
}

void App::SelectAllInBox(int boxId) {
    Box* b = cfg_.Find(boxId);
    if (!b || b->IsText() || b->IsMapped() || b->icons.empty()) return;
    cfg_.selBox = boxId;
    cfg_.selIdx.clear();
    for (int i = 0; i < (int)b->icons.size(); ++i) cfg_.selIdx.push_back(i);
    overlay_.Paint(true);
}

// 方向键：以"当前焦点"（选中集合里最大的那个）为基准走一格，滚出可视区就跟着滚
void App::MoveSelection(int dx, int dy) {
    Box* b = cfg_.Find(cfg_.selBox);
    if (!b || b->IsText() || b->IsMapped() || b->icons.empty()) return;
    int n = (int)b->icons.size();
    int cur = cfg_.selIdx.empty() ? 0 : *std::max_element(cfg_.selIdx.begin(), cfg_.selIdx.end());
    int cols = b->Cols(cfg_.padding);
    if (cols < 1) cols = 1;
    int r = cur / cols, c = cur % cols;
    c += dx;
    r += dy;
    if (c < 0) c = 0;
    if (c > cols - 1) c = cols - 1;
    if (r < 0) r = 0;
    int t = r * cols + c;
    if (t > n - 1) t = n - 1;

    cfg_.selIdx.clear();
    cfg_.selIdx.push_back(t);

    // 跟着滚动，保证目标格子落在可视区里
    int vis = b->VisibleRows(cfg_.padding);
    int row = t / cols;
    if (vis > 0) {
        if (row < b->scroll) b->scroll = row;
        if (row > b->scroll + vis - 1) b->scroll = row - vis + 1;
        b->ClampScroll(cfg_.padding, n);
    }
    overlay_.Paint(true);
}

// Delete：把选中的一批一起放回桌面（和右键"一起放回桌面"同一条路径）
void App::ReleaseSelectionToDesktop() {
    Box* b = cfg_.Find(cfg_.selBox);
    if (!b) return;
    std::vector<int> idxs = cfg_.selIdx;
    std::sort(idxs.begin(), idxs.end());
    int n = 0;
    for (int k = (int)idxs.size() - 1; k >= 0; --k)
        if (ReleaseIcon(*b, idxs[k], POINT{ -200000, -200000 })) ++n;
    cfg_.ClearSelection();
    cfg_.rubber = false;
    LayoutBox(*b, true);
    Save();
    iconCache_.DropDesktopMap();
    icons_.Refresh();
    overlay_.Paint(true);
    Log(L"键盘放回桌面: %d 个", n);
}

// 一批图标一起拖：落到桌面就全部放回桌面，落到别的盒子就全部搬过去，同盒内则整块重排
void App::DropIconMulti(int boxId, const std::vector<int>& idxs, POINT screenPt) {
    Box* src = cfg_.Find(boxId);
    if (!src || idxs.empty()) return;

    // 先找落点在哪个盒子（和单个拖动同一套判定）
    int dstId = 0, insertAt = -1;
    for (int i = (int)cfg_.boxes.size() - 1; i >= 0; --i) {
        Box& b = cfg_.boxes[i];
        RECT hit = b.VisibleRect();
        if (!PtInRect2(hit, screenPt)) continue;
        dstId = b.id;
        if (!b.collapsed) {
            int cols = b.Cols(cfg_.padding);
            int cw = b.CellWidth(cfg_.padding), ch = b.CellHeight(cfg_.padding);
            int cx = screenPt.x - (b.rc.left + cfg_.padding);
            int cy = screenPt.y - (b.rc.top + kHeaderHeight + cfg_.padding);
            int c = cx < 0 ? 0 : cx / cw;
            int r = cy < 0 ? 0 : cy / ch;
            if (c > cols - 1) c = cols - 1;
            insertAt = r * cols + c;
            if (insertAt > (int)b.icons.size()) insertAt = (int)b.icons.size();
        }
        break;
    }

    int moved = 0;
    if (dstId == 0) {
        // 全部放回桌面，依次错开 18px，不至于全叠在一点
        for (int k = (int)idxs.size() - 1; k >= 0; --k) {
            POINT p = { screenPt.x + k * 18, screenPt.y + k * 18 };
            if (ReleaseIcon(*src, idxs[k], p)) ++moved;
        }
    } else if (dstId == boxId) {
        // 同盒内整块挪位置：按原顺序取出再插入
        std::vector<std::wstring> block;
        for (int k = (int)idxs.size() - 1; k >= 0; --k) {
            block.insert(block.begin(), src->icons[idxs[k]]);
            src->icons.erase(src->icons.begin() + idxs[k]);
        }
        int adj = 0;
        for (int id : idxs) if (id < insertAt) ++adj;
        int at = insertAt - adj;
        if (at < 0) at = 0;
        if (at > (int)src->icons.size()) at = (int)src->icons.size();
        src->icons.insert(src->icons.begin() + at, block.begin(), block.end());
        moved = (int)block.size();
        Log(L"批量重排: %d 个 -> 盒子 %d 位置 %d", moved, boxId, at);
    } else {
        Box* dst = cfg_.Find(dstId);
        if (dst) {
            std::vector<std::wstring> block;
            for (int id : idxs) {
                std::wstring path = src->icons[id];
                std::wstring newPath = path;
                if (!IsVirtual(path)) {
                    std::wstring dir = BoxDir(dst->id);
                    if (!dir.empty()) {
                        std::wstring target = UniquePath(dir, path);
                        if (MoveFileExW(path.c_str(), target.c_str(),
                                        MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING)) {
                            iconCache_.TakeCache(path, target);
                            newPath = target;
                        } else {
                            Log(L"批量跨盒移动失败: %ls (err=%lu)", path.c_str(), GetLastError());
                        }
                    }
                }
                block.push_back(newPath);
            }
            for (int k = (int)idxs.size() - 1; k >= 0; --k) src->icons.erase(src->icons.begin() + idxs[k]);
            int at = insertAt < 0 ? (int)dst->icons.size() : insertAt;
            if (at > (int)dst->icons.size()) at = (int)dst->icons.size();
            dst->icons.insert(dst->icons.begin() + at, block.begin(), block.end());
            LayoutBox(*dst, false);
            moved = (int)block.size();
            Log(L"批量移动: %d 个 从盒子 %d 到 %d", moved, boxId, dstId);
        }
    }

    cfg_.ClearSelection();
    LayoutBox(*src, false);
    Save();
    iconCache_.DropDesktopMap();
    icons_.Refresh();
    overlay_.Paint(true);
}

// ---------------------------------------------------------------- 把图标拖出盒子
// 落点判定：同一个盒子 -> 按落点重排；另一个盒子 -> 文件搬到那个盒子的目录；盒子外 -> 搬回桌面
// 多选拖动时：如果按下的这个图标在选中集合里，就整批一起动
std::vector<int> App::MultiDragIndices(int boxId, int index) const {
    std::vector<int> out;
    if (cfg_.selBox != boxId || cfg_.selIdx.size() < 2) return out;
    if (std::find(cfg_.selIdx.begin(), cfg_.selIdx.end(), index) == cfg_.selIdx.end()) return out;
    out = cfg_.selIdx;
    std::sort(out.begin(), out.end());
    return out;
}

void App::DropIcon(int boxId, int index, POINT screenPt) {
    Box* src = cfg_.Find(boxId);
    if (!src || index < 0 || index >= (int)src->icons.size()) return;

    // ---- 多选批量：拖的是一个"选中集合"，就整批处理
    std::vector<int> multi = MultiDragIndices(boxId, index);
    if (!multi.empty()) {
        DropIconMulti(boxId, multi, screenPt);
        return;
    }

    std::wstring path = src->icons[index];

    // 1) 落在哪个盒子（取最上面的那个）
    int dstId = 0, insertAt = -1;
    for (int i = (int)cfg_.boxes.size() - 1; i >= 0; --i) {
        Box& b = cfg_.boxes[i];
        RECT hit = b.VisibleRect();
        if (!PtInRect2(hit, screenPt)) continue;
        dstId = b.id;
        if (!b.collapsed && b.icons.size() > 0) {
            // 落点对应第几个格子（夹到有效范围内）
            int cols = b.Cols(cfg_.padding);
            int cw   = b.CellWidth(cfg_.padding);
            int ch   = b.CellHeight(cfg_.padding);
            int cx = screenPt.x - (b.rc.left + cfg_.padding);
            int cy = screenPt.y - (b.rc.top + kHeaderHeight + cfg_.padding);
            int c = cx < 0 ? 0 : cx / cw;
            int r = cy < 0 ? 0 : cy / ch;
            if (c > cols - 1) c = cols - 1;
            insertAt = r * cols + c;
            if (insertAt > (int)b.icons.size()) insertAt = (int)b.icons.size();
        }
        break;
    }

    cfg_.ClearSelection();

    if (dstId == 0) {
        // ---- 落在盒子外：文件搬回桌面，图标摆在松手的位置
        // 按住 Ctrl 拖出 = 复制一份到桌面（原文件留在盒子里），和资源管理器一个直觉
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        ReleaseIcon(*src, index, screenPt, ctrl);
    } else if (dstId == boxId) {
        // ---- 同一个盒子内重排
        src->icons.erase(src->icons.begin() + index);
        if (insertAt > index) --insertAt;
        if (insertAt < 0) insertAt = 0;
        if (insertAt > (int)src->icons.size()) insertAt = (int)src->icons.size();
        src->icons.insert(src->icons.begin() + insertAt, path);
        Log(L"重排: %ls -> 盒子 %d 位置 %d", path.c_str(), boxId, insertAt);
    } else {
        // ---- 移到另一个盒子：文件也要搬到那个盒子的目录
        Box* dst = cfg_.Find(dstId);
        if (dst) {
            std::wstring newPath = path;
            if (!IsVirtual(path)) {
                std::wstring dir = BoxDir(dst->id);
                if (!dir.empty()) {
                    std::wstring target = UniquePath(dir, path);
                    if (MoveFileExW(path.c_str(), target.c_str(),
                                    MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING)) {
                        iconCache_.TakeCache(path, target);
                        newPath = target;
                    }
                    else
                        Log(L"跨盒移动文件失败: %ls (err=%lu)", path.c_str(), GetLastError());
                }
            }
            src->icons.erase(src->icons.begin() + index);
            if (insertAt < 0 || insertAt > (int)dst->icons.size()) insertAt = (int)dst->icons.size();
            dst->icons.insert(dst->icons.begin() + insertAt, newPath);
            LayoutBox(*dst, false);
            Log(L"移动: %ls 从盒子 %d 到盒子 %d", newPath.c_str(), boxId, dstId);
        }
    }

    LayoutBox(*src, false);
    Save();
    iconCache_.DropDesktopMap();
    overlay_.Paint(true);
}

// ---------------------------------------------------------------- 开机自启
static const wchar_t* kRunKey  = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* kRunName = L"FeiZhuoDeskBox";

bool App::ApplyAutoStart(bool on) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;

    bool ok = false;
    if (on) {
        wchar_t exe[MAX_PATH] = {0};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring val = L"\"" + std::wstring(exe) + L"\"";
        ok = RegSetValueExW(key, kRunName, 0, REG_SZ, (const BYTE*)val.c_str(),
                            (DWORD)((val.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
    } else {
        RegDeleteValueW(key, kRunName);
        ok = true;
    }
    RegCloseKey(key);
    Log(L"开机自启: %ls -> %ls", on ? L"开启" : L"关闭", ok ? L"成功" : L"失败");
    return ok;
}

bool App::IsAutoStart() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return false;
    wchar_t buf[MAX_PATH * 2] = {0};
    DWORD cb = sizeof(buf), type = 0;
    bool found = RegQueryValueExW(key, kRunName, nullptr, &type, (BYTE*)buf, &cb) == ERROR_SUCCESS;
    RegCloseKey(key);
    return found;
}

// 图标 -> 归属关系同步（自绘版：只负责认领新图标 + 清理失效图标）
void App::SyncWithDesktop(bool force) {
    if (dragging) return;
    if (!icons_.Ready()) return;
    if (!icons_.Refresh()) return;

    bool changed = false;

    // 1) 盒内文件被删掉 / 移走 -> 从盒子移除
    for (auto& b : cfg_.boxes) {
        for (auto it = b.icons.begin(); it != b.icons.end();) {
            bool alive = IsVirtual(*it) ||
                         GetFileAttributesW(it->c_str()) != INVALID_FILE_ATTRIBUTES;
            if (!alive) { it = b.icons.erase(it); changed = true; }
            else ++it;
        }
    }

    std::map<std::wstring, int> owner;          // 文件路径 -> 盒子 id
    for (auto& b : cfg_.boxes)
        for (auto& p : b.icons) owner[p] = b.id;

    // 2) 未归属的图标被拖进盒子 -> 把文件搬进盒子目录
    std::map<std::wstring, int> newStable;
    for (auto& it : icons_.Items()) {
        std::wstring srcPath = iconCache_.PathOfDesktopName(it.name);
        if (!srcPath.empty() && owner.count(srcPath)) continue;

        auto lp = lastPos_.find(it.name);
        int st = (lp != lastPos_.end() && lp->second.x == it.pt.x && lp->second.y == it.pt.y)
                 ? stableCnt_[it.name] + 1 : 0;
        newStable[it.name] = st;
        // 常规节奏下要"连续两拍位置不变"才认领，避免用户拖过去的途中被抢走；
        // 但松手后会 force 一次，直接认领——这就是"松手即入袋"的手感
        if (!force && st < 1) continue;

        POINT sp = it.pt;
        if (!icons_.ClientToScreenPt(sp)) continue;
        // 用整个图标格子（不是中心点）判定：只要有一块压进盒子内容区就认领，
        // 用户不需要把图标精确拖到某个格子上
        RECT cell = { sp.x, sp.y, sp.x + cfg_.cellW, sp.y + cfg_.cellH };

        for (auto& b : cfg_.boxes) {
            if (b.collapsed) continue;                    // 折叠时内容区藏起来了，不认领
            if (!b.HasIcons()) continue;                  // 便签/日历盒子不收图标
            RECT content = b.VisibleRect();
            content.top += kHeaderHeight;                 // 标题栏不算内容区
            RECT inter;
            if (!IntersectRect(&inter, &cell, &content)) continue;
            if (RectW(inter) * RectH(inter) < (cfg_.cellW * cfg_.cellH) / 4) continue;

            if (srcPath.empty() || !AdoptIcon(b, srcPath)) continue;

            owner[srcPath] = b.id;
            LayoutBox(b, false);
            changed = true;
            Log(L"认领图标 \"%ls\" -> 盒子 %d（共 %d 个）", it.name.c_str(), b.id, (int)b.icons.size());
            break;
        }
    }

    lastPos_.clear();
    stableCnt_.swap(newStable);
    for (auto& it : icons_.Items()) lastPos_[it.name] = it.pt;

    if (changed) {
        Save();
        iconCache_.DropDesktopMap();   // 只重建桌面名映射，位图留着（换目录的快捷方式靠它保住图标）
        overlay_.Paint(true);
    }
}

// 落点对应第几格（用于拖拽时预告"会放到这里"）
int App::CellIndexAt(const Box& b, POINT screenPt) const {
    if (b.collapsed) return -1;
    RECT content = b.VisibleRect();
    content.top += kHeaderHeight;
    if (!PtInRect2(content, screenPt)) return -1;
    int cols = b.Cols(cfg_.padding);
    if (cols < 1) cols = 1;
    int cw = b.CellWidth(cfg_.padding);
    int ch = b.CellHeight(cfg_.padding);
    int cx = screenPt.x - (b.rc.left + cfg_.padding);
    int cy = screenPt.y - (b.rc.top + kHeaderHeight + cfg_.padding);
    int c = cx < 0 ? 0 : cx / cw;
    int r = cy < 0 ? 0 : cy / ch;
    if (c > cols - 1) c = cols - 1;
    int idx = r * cols + c;
    if (idx > (int)b.icons.size()) idx = (int)b.icons.size();
    return idx;
}

// 拖放悬停：哪个盒子该变成玻璃接收区
void App::SetDropHover(int id, POINT screenPt) {
    // 拖文件悬停在卷起的盒子上 → 自动展开（离开或放下后收回）
    for (auto& b : cfg_.boxes) {
        if (b.autoExpanded && b.id != id) { b.collapsed = true; b.autoExpanded = false; LayoutBox(b, false); }
    }
    int cell = -1;
    if (id != 0) {
        Box* b = cfg_.Find(id);
        if (b) {
            if (b->collapsed && b->HasIcons()) {
                b->collapsed = false;
                b->autoExpanded = true;
                LayoutBox(*b, false);
            }
            cell = CellIndexAt(*b, screenPt);
        }
    }
    if (dropHover == id && dropHoverCell == cell) return;
    dropHover = id;
    dropHoverCell = cell;
    overlay_.SetHover(id, cell);
    overlay_.Paint(true);
}

// 松手那一瞬间：桌面被选中的图标就是用户正在拖的东西，直接搬进盒子。
// 这样不用等 ListView 把坐标写回去（那是之前 1.6 秒延迟的来源）。
bool App::DropSelectionInto(Box& b) {
    std::vector<std::wstring> names = icons_.SelectedNames();
    if (names.empty()) {
        Log(L"松手认领: 桌面没有选中项，交给常规同步");
        return false;
    }
    bool moved = false;
    int at = dropHoverCell;          // 拖拽时已经预告了落点，就放在那一格
    for (auto& nm : names) {
        std::wstring path = iconCache_.PathOfDesktopName(nm);
        if (path.empty()) { Log(L"松手认领: \"%ls\" 不是文件，跳过", nm.c_str()); continue; }
        bool already = false;
        for (auto& p : b.icons) if (_wcsicmp(p.c_str(), path.c_str()) == 0) { already = true; break; }
        if (already) continue;
        if (AdoptIcon(b, path, at)) {
            moved = true;
            if (at >= 0) ++at;
            Log(L"松手即入: \"%ls\" -> 盒子 %d", nm.c_str(), b.id);
        }
    }
    if (moved) {
        LayoutBox(b, false);
        Save();
        iconCache_.DropDesktopMap();
        overlay_.Paint(true);
    }
    return moved;
}

void App::RequestQuickSync() {
    quickSyncAt_ = GetTickCount() + 60;      // 等 shell 把图标坐标写回桌面再读
    if (!quickSyncAt_) quickSyncAt_ = 1;
}

void App::QuickSync() {
    quickSyncAt_ = 0;
    // 先把"玻璃接收区"恢复成正常盒子，再同步，让图标直接出现在格子里（不闪两下）
    SetDropHover(0);
    SyncWithDesktop(true);
    overlay_.Paint(true);
}

// 拖拽期间让窗口能接住系统拖放（区域的设置与回退在 Overlay 里做）
void App::BeginDropMode() {
    dropOffAt_ = 0;
    overlay_.SetDropMode(true);
}

void App::EndDropModeSoon() {
    dropOffAt_ = GetTickCount() + 300;   // 等 Drop 事件处理完再恢复鼠标穿透
    if (!dropOffAt_) dropOffAt_ = 1;
}

void App::Tick() {
    EnsureAttached();
    // 拖放刚结束：立刻同步一次（不等常规 800ms 节拍），松手就进盒子
    if (quickSyncAt_ && (LONG)(GetTickCount() - quickSyncAt_) >= 0) QuickSync();
    // 拖放结束 300ms 后恢复鼠标穿透（让窗口重新变成纯显示层）
    if (dropOffAt_ && (LONG)(GetTickCount() - dropOffAt_) >= 0) {
        dropOffAt_ = 0;
        overlay_.SetDropMode(false);
    }
    // 桌面枚举要跨进程 SendMessage 拿每个图标的文字和坐标，比较重。
    static int n = 0;
    if (++n % 2 == 0) SyncWithDesktop();

    // 映射盒子：约每 1 秒扫一次绑定的文件夹，文件增删立刻反映到盒子
    static DWORD lastMap = 0;
    DWORD nowMs = GetTickCount();
    if (nowMs - lastMap >= 900) {
        lastMap = nowMs;
        bool anyChanged = false;
        for (auto& b : cfg_.boxes) {
            if (!b.IsMapped() || b.collapsed) continue;
            if (RefreshMappedBox(b)) anyChanged = true;
        }
        if (anyChanged) overlay_.Paint(true);
    }
    // 自动整理：开了开关就每 ~2.5 秒看一眼桌面，桌面新出现的文件按规则进盒
    if (cfg_.autosort) {
        static DWORD lastAuto = 0;
        if (nowMs - lastAuto >= 2500) {
            lastAuto = nowMs;
            int moved = AutoSortDesktop();
            if (moved > 0) {
                Save();
                icons_.Refresh();
                overlay_.Paint(true);
            }
        }
    }
    // 日历盒子：分钟变了才重画
    {
        static WORD lastMin = 0xFFFF;
        SYSTEMTIME st;
        GetLocalTime(&st);
        if (st.wMinute != lastMin) {
            lastMin = st.wMinute;
            for (auto& b : cfg_.boxes) if (b.IsClock() && !b.collapsed) { overlay_.Paint(true); break; }
        }
    }

    overlay_.EnsureZOrder();
    overlay_.Paint();
}

// ---------------------------------------------------------------- 往盒子里添加快捷方式
std::wstring DesktopDirectory() {
    wchar_t buf[MAX_PATH] = {0};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY | CSIDL_FLAG_CREATE,
                                   nullptr, SHGFP_TYPE_CURRENT, buf)))
        return buf;
    return L"";
}

namespace {

std::wstring PickUniqueLnk(const std::wstring& dir, const std::wstring& base) {
    std::wstring path = dir + L"\\" + base + L".lnk";
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return path;
    for (int i = 2; i < 1000; ++i) {
        wchar_t suffix[16];
        swprintf_s(suffix, L" (%d)", i);
        path = dir + L"\\" + base + suffix + L".lnk";
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return path;
    }
    return L"";
}

// 用 IShellLink 生成 .lnk
bool MakeLnk(const std::wstring& target, const std::wstring& lnkPath) {
    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IShellLinkW, (void**)&sl)) || !sl) return false;

    sl->SetPath(target.c_str());
    DWORD attr = GetFileAttributesW(target.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        sl->SetWorkingDirectory(target.c_str());
    } else {
        size_t p = target.find_last_of(L'\\');
        if (p != std::wstring::npos) sl->SetWorkingDirectory(target.substr(0, p).c_str());
    }
    sl->SetIconLocation(target.c_str(), 0);

    bool ok = false;
    IPersistFile* pf = nullptr;
    if (SUCCEEDED(sl->QueryInterface(IID_IPersistFile, (void**)&pf)) && pf) {
        ok = SUCCEEDED(pf->Save(lnkPath.c_str(), TRUE));
        pf->Release();
    }
    sl->Release();
    return ok;
}

void SplitBase(const std::wstring& path, std::wstring& dir, std::wstring& base) {
    size_t p = path.find_last_of(L"\\/");
    if (p == std::wstring::npos) { dir.clear(); base = path; return; }
    dir  = path.substr(0, p);
    base = path.substr(p + 1);
    size_t dot = base.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) base = base.substr(0, dot);
}

} // namespace

// 在桌面为 target 建一个 .lnk（重名自动加序号）
bool CreateDesktopShortcut(const std::wstring& target, std::wstring& outLnk, std::wstring& outShowName) {
    std::wstring desk = DesktopDirectory();
    if (desk.empty()) return false;

    std::wstring tdir, base;
    SplitBase(target, tdir, base);
    if (base.empty()) base = L"快捷方式";

    std::wstring lnk = PickUniqueLnk(desk, base);
    if (lnk.empty()) return false;

    HRESULT ci = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool ok = MakeLnk(target, lnk);
    if (SUCCEEDED(ci)) CoUninitialize();
    if (!ok) return false;

    outLnk = lnk;
    // 显示名必须取自最终文件（重名时带 " (2)"），否则归入盒子时找不到图标
    std::wstring fdir, fbase;
    SplitBase(lnk, fdir, fbase);
    outShowName = fbase.empty() ? base : fbase;
    return true;
}

void App::AddShortcutToBox(int boxId, bool folder, HWND owner) {
    Box* b = cfg_.Find(boxId);
    if (!b) return;

    std::vector<std::wstring> targets;

    if (folder) {
        BROWSEINFOW bi = {0};
        bi.hwndOwner = owner;
        bi.lpszTitle = L"选择要放进盒子的文件夹";
        bi.ulFlags   = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
        if (!pidl) return;
        wchar_t buf[MAX_PATH] = {0};
        SHGetPathFromIDListW(pidl, buf);
        CoTaskMemFree(pidl);
        if (buf[0]) targets.push_back(buf);
    } else {
        std::vector<wchar_t> buf(64 * 1024, 0);
        OPENFILENAMEW ofn = {0};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner   = owner;
        ofn.lpstrFilter = L"所有文件\0*.*\0";
        ofn.lpstrFile   = buf.data();
        ofn.nMaxFile    = (DWORD)buf.size();
        ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR |
                          OFN_ALLOWMULTISELECT | OFN_EXPLORER;
        if (!GetOpenFileNameW(&ofn)) return;
        // 多选时 buf = "目录\0文件1\0文件2\0\0"
        std::wstring dirOrFile = buf.data();
        const wchar_t* p = buf.data() + dirOrFile.size() + 1;
        if (*p == 0) {
            targets.push_back(dirOrFile);
        } else {
            while (*p) {
                std::wstring f = p;
                targets.push_back(dirOrFile + L"\\" + f);
                p += f.size() + 1;
            }
        }
    }
    if (targets.empty()) { Log(L"添加快捷方式: 没有选中任何路径"); return; }

    int added = 0;
    for (auto& target : targets) {
        std::wstring lnk, show;
        if (!CreateDesktopShortcut(target, lnk, show)) {
            Log(L"添加快捷方式失败: %ls", target.c_str());
            continue;
        }
        iconCache_.DropDesktopMap();

        // v5：快捷方式建在桌面后直接搬进盒子目录，菜单点完就已经在盒子里
        if (!AdoptIcon(*b, lnk)) {
            b->icons.push_back(lnk);
            Log(L"添加快捷方式: %ls 暂时留在桌面", lnk.c_str());
        }
        ++added;
        Log(L"已添加快捷方式: %ls -> 盒子 %d", lnk.c_str(), boxId);
    }

    if (!added) return;
    if (b->collapsed) b->collapsed = false;    // 加东西就把盒子展开，否则看不见效果
    LayoutBox(*b, false);
    Save();
    iconCache_.DropDesktopMap();
    overlay_.Paint(true);
}
