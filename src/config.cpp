// config.cpp —— 配置读写（UTF-8 文本，行式 key=value，解析健壮、无需第三方库）
#include "config.h"
#include <shlobj.h>

// ------------------------------------------------------------------ 工具
std::wstring Utf8ToW(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &out[0], n);
    return out;
}

std::string WToUtf8(const std::wstring& s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}

void Log(const wchar_t* fmt, ...) {
    static std::wstring path;
    if (path.empty()) {
        wchar_t ov[MAX_PATH] = {0};
        if (GetEnvironmentVariableW(L"FEIZHUO_DESKBOX_CFG", ov, MAX_PATH) && ov[0]) {
            // 测试模式：日志写在测试配置旁边，不污染用户真实日志
            std::wstring p = ov;
            size_t slash = p.find_last_of(L'\\');
            path = (slash == std::wstring::npos ? std::wstring() : p.substr(0, slash + 1)) + L"deskbox.log";
        } else {
            path = ConfigDir();
            if (path.empty()) return;
            path += L"\\deskbox.log";
        }
    }
    FILE* f = _wfopen(path.c_str(), L"a, ccs=UTF-8");
    if (!f) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    fwprintf(f, L"[%02d:%02d:%02d] ", st.wHour, st.wMinute, st.wSecond);
    va_list ap;
    va_start(ap, fmt);
    vfwprintf(f, fmt, ap);
    va_end(ap);
    fwprintf(f, L"\n");
    fclose(f);
}

std::wstring ConfigDir() {
    wchar_t buf[MAX_PATH] = {0};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, buf))) return L"";
    std::wstring base = buf;
    std::wstring dir  = base + L"\\FeiZhuoDeskBox";

    // 首次改名：把旧目录 DeskBox 的配置搬过来，用户设置不丢
    if (GetFileAttributesW(dir.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::wstring oldDir = base + L"\\DeskBox";
        std::wstring oldCfg = oldDir + L"\\deskbox.cfg";
        CreateDirectoryW(dir.c_str(), nullptr);
        if (GetFileAttributesW(oldCfg.c_str()) != INVALID_FILE_ATTRIBUTES) {
            std::wstring newCfg = dir + L"\\deskbox.cfg";
            CopyFileW(oldCfg.c_str(), newCfg.c_str(), FALSE);
        }
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::wstring ConfigPath() {
    // 自测用：把配置指到临时文件，完全不碰用户真实数据
    wchar_t ov[MAX_PATH] = {0};
    if (GetEnvironmentVariableW(L"FEIZHUO_DESKBOX_CFG", ov, MAX_PATH) && ov[0])
        return ov;
    std::wstring dir = ConfigDir();
    if (dir.empty()) return L"";
    return dir + L"\\deskbox.cfg";
}

// ------------------------------------------------------------------ 读取
static std::string ReadFileUtf8(const std::wstring& path) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return std::string();
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len <= 0) { fclose(f); return std::string(); }
    std::string s((size_t)len, '\0');
    fread(&s[0], 1, (size_t)len, f);
    fclose(f);
    // 去掉 UTF-8 BOM
    if (s.size() >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF)
        s = s.substr(3);
    return s;
}

static std::wstring TrimW(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

static std::vector<std::wstring> SplitLines(const std::wstring& text) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (size_t i = 0; i < text.size(); ++i) {
        wchar_t c = text[i];
        if (c == L'\r') continue;
        if (c == L'\n') { out.push_back(cur); cur.clear(); }
        else cur.push_back(c);
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

void InitSystemMetrics(AppConfig& cfg) {
    // 格子尺寸由"图标大小"档位决定（默认 78x88 / 图标 48），不再跟随系统网格：
    // 盒内图标是自己画的，不受桌面网格约束
    if (cfg.cellW < 48 || cfg.cellW > 200) cfg.cellW = 78;
    if (cfg.cellH < 48 || cfg.cellH > 220) cfg.cellH = cfg.cellW + 10;
    if (cfg.iconSize < 24 || cfg.iconSize > 128) cfg.iconSize = cfg.cellW - 30;
    if (cfg.padding <= 0) cfg.padding = kPadding;
    if (cfg.snapTol <= 0) cfg.snapTol = 24;
    Log(L"格子尺寸 = %d x %d，图标 %d", cfg.cellW, cfg.cellH, cfg.iconSize);
}

bool LoadConfig(AppConfig& cfg) {
    cfg.boxes.clear();
    cfg.pending.clear();
    cfg.ver = 0;                 // 0 = 老配置（没有 ver 字段）
    std::string raw = ReadFileUtf8(ConfigPath());
    if (raw.empty()) { cfg.ver = 3; return false; }

    std::vector<std::wstring> lines = SplitLines(Utf8ToW(raw));
    Box* cur = nullptr;
    bool inPending = false;
    for (auto& ln : lines) {
        std::wstring line = TrimW(ln);
        if (line.empty() || line[0] == L'#' || line[0] == L';') continue;

        if (line == L"[box]") {
            cfg.boxes.push_back(Box());
            cur = &cfg.boxes.back();
            cur->id = (int)cfg.boxes.size();
            inPending = false;
            continue;
        }
        if (line == L"[pending]") { cur = nullptr; inPending = true; continue; }

        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;
        std::wstring k = TrimW(line.substr(0, eq));
        std::wstring v = TrimW(line.substr(eq + 1));

        if (inPending) {
            // p=<卷序列号 x>|<文件索引高 x>|<文件索引低 x>|<桌面路径>
            if (k == L"p") {
                size_t p3 = v.find_last_of(L'|');
                if (p3 != std::wstring::npos && p3 + 1 < v.size()) {
                    std::wstring path = v.substr(p3 + 1);
                    std::wstring rest = v.substr(0, p3);
                    size_t p2 = rest.find_last_of(L'|');
                    if (p2 != std::wstring::npos) {
                        std::wstring lo = rest.substr(p2 + 1);
                        std::wstring rest2 = rest.substr(0, p2);
                        size_t p1 = rest2.find_last_of(L'|');
                        if (p1 != std::wstring::npos) {
                            FileIdRec r;
                            r.vol = (unsigned)wcstoul(rest2.substr(0, p1).c_str(), nullptr, 16);
                            r.hi  = (unsigned)wcstoul(rest2.substr(p1 + 1).c_str(), nullptr, 16);
                            r.lo  = (unsigned)wcstoul(lo.c_str(), nullptr, 16);
                            if (!path.empty()) cfg.pending[path] = r;
                        }
                    }
                }
            }
            continue;
        }

        if (!cur) { // 全局段
            if (k == L"ver") cfg.ver = _wtoi(v.c_str());
            else if (k == L"cellW") cfg.cellW = _wtoi(v.c_str());
            else if (k == L"cellH") cfg.cellH = _wtoi(v.c_str());
            else if (k == L"padding") cfg.padding = _wtoi(v.c_str());
            else if (k == L"visible") cfg.visible = _wtoi(v.c_str()) != 0;
            else if (k == L"snapTol") cfg.snapTol = _wtoi(v.c_str());
            else if (k == L"autostart") cfg.autostart = _wtoi(v.c_str());
            else if (k == L"iconsize") cfg.iconSize = _wtoi(v.c_str());
            else if (k == L"autosort") cfg.autosort = _wtoi(v.c_str()) != 0;
            else if (k == L"recent") cfg.recent.push_back(v);
            continue;
        }

        if (k == L"id") cur->id = _wtoi(v.c_str());
        else if (k == L"name") cur->name = v;
        else if (k == L"x") cur->rc.left = _wtoi(v.c_str());
        else if (k == L"y") cur->rc.top = _wtoi(v.c_str());
        else if (k == L"w") cur->rc.right = cur->rc.left + _wtoi(v.c_str());
        else if (k == L"h") cur->rc.bottom = cur->rc.top + _wtoi(v.c_str());
        else if (k == L"color") cur->color = (COLORREF)wcstoul(v.c_str(), nullptr, 0);
        else if (k == L"alpha") cur->alpha = _wtoi(v.c_str());
        else if (k == L"locked") cur->locked = _wtoi(v.c_str()) != 0;
        else if (k == L"collapsed") cur->collapsed = _wtoi(v.c_str()) != 0;
        else if (k == L"view") cur->view = _wtoi(v.c_str());
        else if (k == L"kind") cur->kind = _wtoi(v.c_str());
        else if (k == L"glass") cur->glass = _wtoi(v.c_str()) != 0 ? 1 : 0;
        else if (k == L"rule") cur->rule = v;
        else if (k == L"path") cur->path = v;
        else if (k == L"icon") cur->icons.push_back(v);
        else if (k == L"atab") cur->activeTab = _wtoi(v.c_str());
        else if (k == L"tab") {
            // 标签名：bar 开头一个新的标签组，后面紧跟它的 ticon 行
            cur->tabNames.push_back(v.empty() ? L"标签" : v);
            cur->tabIcons.push_back({});
        }
        else if (k == L"ticon") {
            if (!cur->tabIcons.empty()) cur->tabIcons.back().push_back(v);
        }
    }

    // 多标签盒子：icons 就是当前页的内容（activeTab 尽量合法）
    for (auto& b : cfg.boxes) {
        // 映射盒子：历史从当前路径开始，图标等内容在 App 里扫描文件夹填充
        if (b.IsMapped()) {
            b.hist.assign(1, b.path);
            b.histPos = 0;
        }
        if (b.tabNames.empty() || b.tabIcons.size() != b.tabNames.size()) {
            b.tabNames.clear();
            b.tabIcons.clear();
            b.activeTab = 0;
            continue;
        }
        if (b.activeTab < 0 || b.activeTab >= (int)b.tabIcons.size()) b.activeTab = 0;
        b.icons = b.tabIcons[b.activeTab];
    }

    InitSystemMetrics(cfg);

    // 数据自愈：
    // 1) 尺寸非法（早期版本 bug 会写出 h=0 的盒子）-> 补成默认尺寸，而不是直接丢弃
    // 2) 多个盒子左上角完全重合 -> 依次错开，避免叠在一起看不见
    std::vector<POINT> seen;
    int shift = 0;
    for (auto& b : cfg.boxes) {
        if (b.name.empty()) b.name = L"盒子";
        if (RectW(b.rc) < kMinBoxW)  b.rc.right  = b.rc.left + kDefaultBoxW;
        if (RectH(b.rc) < kMinBoxH)  b.rc.bottom = b.rc.top  + kDefaultBoxH;

        bool dup = false;
        for (auto& p : seen) {
            if (p.x == b.rc.left && p.y == b.rc.top) { dup = true; break; }
        }
        if (dup) {
            ++shift;
            OffsetRect(&b.rc, shift * 26, shift * 26);
        }
        POINT p = { b.rc.left, b.rc.top };
        seen.push_back(p);
    }

    // v2 -> v3 迁移：旧版本盒子是"浮在真图标上方的半透明底"，alpha 只有 70 左右；
    // 新版本盒子自己画图标，底色太透明会看不清，同时高度按新的紧凑格子重算。
    if (cfg.ver < 3) {
        for (auto& b : cfg.boxes) {
            if (b.alpha < 160) b.alpha = 212;
            if (!b.collapsed && !b.icons.empty()) {
                int need = b.NeededHeight((int)b.icons.size(), cfg.padding);
                if (RectH(b.rc) > need) b.rc.bottom = b.rc.top + need;
            }
        }
        cfg.ver = 3;
        SaveConfig(cfg);
    }

    // v3 -> v4 迁移：v20 起界面按系统 DPI 缩放，盒子的坐标/尺寸存的是真实像素。
    // 老配置是在 100% 下量出来的，换到 150% 屏幕会显得又小又挤，这里整体放大一次。
    if (cfg.ver < 4) {
        if (kScale > 1.001f) {
            for (auto& b : cfg.boxes) {
                b.rc.left   = S(b.rc.left);
                b.rc.top    = S(b.rc.top);
                b.rc.right  = S(b.rc.right);
                b.rc.bottom = S(b.rc.bottom);
            }
            cfg.cellW    = S(cfg.cellW);
            cfg.cellH    = S(cfg.cellH);
            cfg.iconSize = S(cfg.iconSize);
            cfg.padding  = S(cfg.padding);
            cfg.snapTol  = S(cfg.snapTol);
        }
        cfg.ver = 4;
        SaveConfig(cfg);
    }
    return !cfg.boxes.empty();
}

bool SaveConfig(const AppConfig& cfg) {
    std::wstring path = ConfigPath();
    if (path.empty()) return false;

    std::string out;
    char buf[256];
    sprintf_s(buf, "ver=4\ncellW=%d\ncellH=%d\niconsize=%d\npadding=%d\nvisible=%d\nsnapTol=%d\nautostart=%d\nautosort=%d\n\n",
              cfg.cellW, cfg.cellH, cfg.iconSize, cfg.padding, cfg.visible ? 1 : 0, cfg.snapTol,
              cfg.autostart, cfg.autosort ? 1 : 0);
    out += buf;

    for (auto& r : cfg.recent) out += "recent=" + WToUtf8(r) + "\n";
    if (!cfg.recent.empty()) out += "\n";

    for (auto& b : cfg.boxes) {
        out += "[box]\n";
        sprintf_s(buf, "id=%d\n", b.id); out += buf;
        out += "name=" + WToUtf8(b.name) + "\n";
        sprintf_s(buf, "x=%d\ny=%d\nw=%d\nh=%d\n", b.rc.left, b.rc.top, RectW(b.rc), RectH(b.rc));
        out += buf;
        sprintf_s(buf, "color=0x%08X\n", (unsigned)b.color); out += buf;
        sprintf_s(buf, "alpha=%d\nlocked=%d\ncollapsed=%d\n", b.alpha, b.locked ? 1 : 0, b.collapsed ? 1 : 0);
        out += buf;
        sprintf_s(buf, "view=%d\nkind=%d\nglass=%d\n", b.view, b.kind, b.glass); out += buf;
        if (!b.rule.empty()) out += "rule=" + WToUtf8(b.rule) + "\n";
        if (b.IsMapped()) {
            // 映射盒子的图标来自文件夹本身，不写进配置（每次按目录重扫）
            out += "path=" + WToUtf8(b.path) + "\n\n";
            continue;
        }
        if (b.IsMulti()) {
            // 多标签：先把当前页刷回数组，再逐页写 tab 段
            std::vector<std::vector<std::wstring>> tabs = b.tabIcons;
            if (b.activeTab >= 0 && b.activeTab < (int)tabs.size()) tabs[b.activeTab] = b.icons;
            sprintf_s(buf, "atab=%d\n", b.activeTab); out += buf;
            for (size_t t = 0; t < b.tabNames.size(); ++t) {
                out += "tab=" + WToUtf8(b.tabNames[t]) + "\n";
                for (auto& ic : tabs[t]) out += "ticon=" + WToUtf8(ic) + "\n";
            }
        } else {
            for (auto& ic : b.icons) out += "icon=" + WToUtf8(ic) + "\n";
        }
        out += "\n";
    }

    if (!cfg.pending.empty()) {
        out += "[pending]\n";
        char idb[160];
        for (auto& kv : cfg.pending) {
            sprintf_s(idb, "p=%08X|%08X|%08X|", kv.second.vol, kv.second.hi, kv.second.lo);
            out += idb;
            out += WToUtf8(kv.first);
            out += "\n";
        }
        out += "\n";
    }

    std::wstring tmp = path + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return false;
    fwrite(out.data(), 1, out.size(), f);
    fclose(f);
    MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
    return true;
}
