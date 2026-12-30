// main.cpp —— 程序入口：隐藏宿主窗口、托盘、定时器、消息分发
#include "app.h"
#include "updater.h"
#include "interaction.h"
#include <dwmapi.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shlwapi.h>

static Interaction      g_input;
static NOTIFYICONDATAW  g_nid;
static bool             g_trayAdded = false;
static UINT             g_taskbarCreatedMsg = 0;
static ULONG_PTR        g_gdiToken = 0;
static HICON            g_icon = nullptr;

// ---------------------------------------------------------------- 托盘图标（运行时绘制）
static HICON CreateTrayIcon(int size) {
    using namespace Gdiplus;
    Bitmap bmp(size, size, PixelFormat32bppARGB);
    Graphics g(&bmp);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.Clear(Color(0, 0, 0, 0));

    float inset = size * 0.08f;
    float rad   = size * 0.22f;
    RectF rc(inset, inset, size - inset * 2, size - inset * 2);
    GraphicsPath path;
    float d = rad * 2;
    path.AddArc(rc.X, rc.Y, d, d, 180, 90);
    path.AddArc(rc.GetRight() - d, rc.Y, d, d, 270, 90);
    path.AddArc(rc.GetRight() - d, rc.GetBottom() - d, d, d, 0, 90);
    path.AddArc(rc.X, rc.GetBottom() - d, d, d, 90, 90);
    path.CloseFigure();

    LinearGradientBrush lg(rc, Color(255, 0x3B, 0x82, 0xF6), Color(255, 0x1B, 0x4F, 0xB0),
                           LinearGradientModeVertical);
    g.FillPath(&lg, &path);

    SolidBrush white(Color(235, 255, 255, 255));
    float cell = rc.Width * 0.26f;
    float gap  = rc.Width * 0.12f;
    float sx   = rc.X + (rc.Width - cell * 2 - gap) / 2;
    float sy   = rc.Y + (rc.Height - cell * 2 - gap) / 2;
    for (int yy = 0; yy < 2; ++yy)
        for (int xx = 0; xx < 2; ++xx)
            g.FillRectangle(&white, sx + xx * (cell + gap), sy + yy * (cell + gap), cell, cell);

    HBITMAP hbm = nullptr;
    bmp.GetHBITMAP(Color(0, 0, 0, 0), &hbm);
    HBITMAP hMask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO ii = {0};
    ii.fIcon    = TRUE;
    ii.hbmColor = hbm;
    ii.hbmMask  = hMask;
    HICON ico = CreateIconIndirect(&ii);
    DeleteObject(hbm);
    DeleteObject(hMask);
    return ico;
}

// ---------------------------------------------------------------- 托盘操作
static void AddTrayIcon(HWND host) {
    ZeroMemory(&g_nid, sizeof(g_nid));
    g_nid.cbSize           = sizeof(g_nid);
    g_nid.hWnd             = host;
    g_nid.uID              = 1;
    g_nid.uFlags           = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_DESKBOX_TRAY;
    if (!g_icon) g_icon = CreateTrayIcon(32);
    g_nid.hIcon = g_icon ? g_icon : LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(g_nid.szTip, APP_TITLE L" - 右键管理");
    g_trayAdded = Shell_NotifyIconW(NIM_ADD, &g_nid) != FALSE;
    if (g_trayAdded) Log(L"托盘图标已添加");
    else             Log(L"托盘图标添加失败");
}

static void RemoveTrayIcon() {
    if (g_trayAdded) {
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        g_trayAdded = false;
    }
}

static POINT CursorPos() {
    POINT p;
    GetCursorPos(&p);
    return p;
}

// ---------------------------------------------------------------- 布局导出 / 导入
// 导出的是“盒子怎么摆、叫什么、什么配色、装哪些图标”这份清单；
// 图标文件本身仍在 %APPDATA%\FeiZhuoDeskBox\boxes\b<id> 里，不在这个文件中。
static void ExportLayout(HWND host) {
    App& app = App::Get();
    app.Save();

    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t path[MAX_PATH] = {0};
    swprintf_s(path, L"飞卓桌面布局_%04d%02d%02d.cfg", st.wYear, st.wMonth, st.wDay);

    OPENFILENAMEW ofn = {0};
    ofn.lStructSize  = sizeof(ofn);
    ofn.hwndOwner    = host;
    ofn.lpstrFilter  = L"飞卓桌面布局 (*.cfg)\0*.cfg\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile    = path;
    ofn.nMaxFile     = MAX_PATH;
    ofn.lpstrDefExt  = L"cfg";
    ofn.lpstrTitle   = L"导出布局";
    ofn.Flags        = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&ofn)) return;

    if (CopyFileW(ConfigPath().c_str(), path, FALSE)) {
        Log(L"布局已导出到 %ls", path);
        MessageBoxW(host,
            L"布局已导出。\n\n导出内容：盒子名称、位置尺寸、配色、图标视图/列表视图、每个盒子里装了哪些图标。\n"
            L"图标文件本身不在这个文件里，仍在 boxes 目录中。",
            L"桌面盒子", MB_ICONINFORMATION);
    } else {
        MessageBoxW(host, L"导出失败：目标位置不可写。", L"桌面盒子", MB_ICONWARNING);
    }
}

static std::string ReadAllBytes(const std::wstring& path) {
    std::string raw;
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return raw;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len > 0 && len < 4 * 1024 * 1024) {
        raw.resize((size_t)len);
        fread(&raw[0], 1, (size_t)len, f);
    }
    fclose(f);
    return raw;
}

static void ImportLayout(HWND host) {
    App& app = App::Get();

    wchar_t path[MAX_PATH] = {0};
    OPENFILENAMEW ofn = {0};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = host;
    ofn.lpstrFilter = L"飞卓桌面布局 (*.cfg)\0*.cfg\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile   = path;
    ofn.nMaxFile    = MAX_PATH;
    ofn.lpstrTitle  = L"导入布局";
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&ofn)) return;

    // 先确认这确实是一份盒子布局，别把随便一个文件覆盖进来
    std::string raw = ReadAllBytes(path);
    if (raw.find("[box]") == std::string::npos && raw.find("ver=") == std::string::npos) {
        MessageBoxW(host, L"这个文件不像是布局文件（找不到 [box] 段）。\n没有做任何修改。",
                    L"桌面盒子", MB_ICONWARNING);
        return;
    }
    if (MessageBoxW(host, L"导入会替换当前的盒子布局（现有配置会先备份成 deskbox.cfg.bak）。\n继续吗？",
                    L"桌面盒子", MB_ICONQUESTION | MB_YESNO) != IDYES)
        return;

    app.Save();
    std::wstring bak = ConfigPath() + L".bak";
    CopyFileW(ConfigPath().c_str(), bak.c_str(), FALSE);
    if (!CopyFileW(path, ConfigPath().c_str(), FALSE)) {
        MessageBoxW(host, L"导入失败：配置文件写入不了。", L"桌面盒子", MB_ICONWARNING);
        return;
    }
    Log(L"布局已从 %ls 导入，旧配置备份到 %ls", path, bak.c_str());
    app.ReloadConfig();
    MessageBoxW(host, L"布局已导入并按新布局重排完成。\n旧配置备份在 deskbox.cfg.bak。",
                L"桌面盒子", MB_ICONINFORMATION);
}

static void ShowTrayMenu(HWND host) {
    App& app = App::Get();
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, 1, L"新建盒子");
    AppendMenuW(menu, MF_STRING, 9, L"新建文字盒子（便签）");
    AppendMenuW(menu, MF_STRING, 13, L"新建日历 / 时钟盒子");
    AppendMenuW(menu, MF_STRING, 2, L"整理全部盒子");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    // 最近使用：最近打开过的 10 个文件，点一下直接开
    if (!app.Config().recent.empty()) {
        HMENU rec = CreatePopupMenu();
        int n = (int)app.Config().recent.size();
        for (int i = 0; i < n; ++i) {
            std::wstring label = PathFindFileNameW(app.Config().recent[i].c_str());
            if (label.size() > 40) label = label.substr(0, 38) + L"…";
            AppendMenuW(rec, MF_STRING, 500 + i, label.c_str());
        }
        AppendMenuW(rec, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(rec, MF_STRING, 599, L"清空最近使用");
        AppendMenuW(menu, MF_POPUP, (UINT_PTR)rec, L"最近使用");
    }

    // 图标大小档位（对全部盒子生效）
    {
        HMENU sz = CreatePopupMenu();
        static const wchar_t* kName[4] = { L"小", L"中", L"大", L"特大" };
        int curIdx = app.IconSizeIndex();
        for (int i = 0; i < 4; ++i)
            AppendMenuW(sz, MF_STRING | (i == curIdx ? MF_CHECKED : 0), 601 + i, kName[i]);
        AppendMenuW(menu, MF_POPUP, (UINT_PTR)sz, L"图标大小");
    }
    AppendMenuW(menu, MF_STRING, 611, L"全部切为图标视图");
    AppendMenuW(menu, MF_STRING, 612, L"全部切为列表视图");

    // 统一配色：一套颜色套到所有盒子（相当于 Coodesker 的皮肤）
    {
        HMENU th = CreatePopupMenu();
        for (int i = 0; i < kThemeColorCount; ++i)
            AppendMenuW(th, MF_STRING, 800 + i, kThemeColors[i].name);
        AppendMenuW(menu, MF_POPUP, (UINT_PTR)th, L"统一配色");
    }
    // 毛玻璃外观：苹果那种半透明磨砂（背后壁纸模糊 + 白纱）
    bool anyGlassAll = true;
    for (auto& b : app.Config().boxes) if (!b.glass) { anyGlassAll = false; break; }
    {
        HMENU gl = CreatePopupMenu();
        AppendMenuW(gl, MF_STRING | (anyGlassAll ? MF_CHECKED : 0), 821, L"全部改成毛玻璃外观");
        AppendMenuW(gl, MF_STRING | (anyGlassAll ? 0 : MF_CHECKED), 822, L"全部改回纯色外观");
        AppendMenuW(menu, MF_POPUP, (UINT_PTR)gl, L"盒子外观");
    }
    AppendMenuW(menu, MF_STRING | (app.Config().autosort ? MF_CHECKED : 0),
                620, L"自动整理新文件（按分类规则）");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 3, app.Config().visible ? L"隐藏所有盒子" : L"显示所有盒子");
    AppendMenuW(menu, MF_STRING, 4, L"撤销所有锁定");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (app.Config().autostart ? MF_CHECKED : 0),
                7, L"随系统启动");
    AppendMenuW(menu, MF_STRING, 8, L"全部分离（图标放回桌面）");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 12, L"按分类规则整理桌面");
    AppendMenuW(menu, MF_STRING, 10, L"导出布局…");
    AppendMenuW(menu, MF_STRING, 11, L"导入布局…");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 5, L"打开配置文件夹");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 901, L"关于我们（飞卓软件 FzDesker）");
    AppendMenuW(menu, MF_STRING, 902, L"检查更新…");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 6, L"退出");

    POINT pt = CursorPos();
    SetForegroundWindow(host);
    int cmd = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_BOTTOMALIGN,
                                  pt.x, pt.y, 0, host, nullptr);
    PostMessageW(host, WM_NULL, 0, 0);
    DestroyMenu(menu);

    switch (cmd) {
    case 1: app.NewBox(pt); break;
    case 9: app.NewTextBox(pt); break;
    case 13: app.NewClock(pt); break;
    case 10: ExportLayout(host); break;
    case 12: {
        int n = app.SortDesktopByRules();
        wchar_t m[128];
        swprintf_s(m, n > 0 ? L"已按规则把 %d 个文件整理进各自的盒子。" : L"没有需要整理的文件（或还没有盒子设置分类规则）。", n);
        MessageBoxW(host, m, L"桌面盒子", MB_ICONINFORMATION);
        break;
    }
    case 11: ImportLayout(host); break;
    case 2: app.ArrangeAll(); break;
    case 3:
        app.Config().visible = !app.Config().visible;
        app.Save();
        app.Canvas().Paint(true);
        break;
    case 4:
        for (auto& b : app.Config().boxes) b.locked = false;
        app.Save();
        app.Canvas().Paint(true);
        break;
    case 5: {
        std::wstring dir = ConfigDir();
        ShellExecuteW(host, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    }
    case 6: PostMessageW(host, WM_CLOSE, 0, 0); break;
    case 599:
        app.Config().recent.clear();
        app.Save();
        break;
    case 611: app.SetAllView(0); break;
    case 612: app.SetAllView(1); break;
    case 8: app.DetachAll(); break;
    case 7: {
        bool on = !app.Config().autostart;
        app.Config().autostart = on ? 1 : 0;
        App::ApplyAutoStart(on);
        app.Save();
        break;
    }
    default: break;
    }

    if (cmd >= 601 && cmd <= 604) {
        app.SetIconSize(cmd - 601);
    } else if (cmd == 620) {
        app.Config().autosort = app.Config().autosort ? 0 : 1;
        app.Save();
        MessageBoxW(host, app.Config().autosort
                    ? L"已开启自动整理：桌面新出现的文件会按各盒子的分类规则自动收进盒子。"
                    : L"已关闭自动整理。", L"桌面盒子", MB_ICONINFORMATION);
    } else if (cmd >= 800 && cmd < 800 + kThemeColorCount) {
        app.ApplyThemeAll(cmd - 800);
    } else if (cmd == 821) {
        app.SetAllGlass(true);
    } else if (cmd == 822) {
        app.SetAllGlass(false);
    } else if (cmd == 901) {
        updater::ShowAbout(host);
    } else if (cmd == 902) {
        updater::CheckAndOffer(host, false);
    } else if (cmd >= 500 && cmd < 599) {
        int i = cmd - 500;
        if (i >= 0 && i < (int)app.Config().recent.size())
            ShellExecuteW(host, L"open", app.Config().recent[i].c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

// ---------------------------------------------------------------- 宿主窗口
static LRESULT CALLBACK HostProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    App& app = App::Get();

    if (msg == g_taskbarCreatedMsg && msg != 0) {
        // 资源管理器重启：重建托盘与桌面绑定
        g_trayAdded = false;
        AddTrayIcon(h);
        app.EnsureAttached();
        return 0;
    }

    switch (msg) {
    case WM_TIMER:
        if (wp == 1) app.Tick();
        else if (wp == 2) {
            // 光标兜底刷新：鼠标停在盒子拉伸边缘时，桌面窗口会把光标改回箭头，
            // 这里每 60ms 补一次，保证一直显示双向箭头
            POINT p = CursorPos();
            HitPart hp = HIT_NONE;
            int id2 = app.Canvas().HitTest(p, &hp);
            if (id2 && IsResizePart(hp))
                ::SetCursor(LoadCursorW(nullptr, CursorIdForPart(hp)));
        }
        return 0;

    case WM_HOTKEY:
        // Ctrl+Alt+B：显示 / 隐藏所有盒子（看不见盒子时热键照样能按回来）
        if (wp == 0xB0B) {
            app.Config().visible = !app.Config().visible;
            app.Save();
            app.Canvas().Paint(true);
        }
        return 0;

    case WM_DESKBOX_PAINT:
        app.Canvas().Paint(true);
        return 0;

    case WM_DESKBOX_UPDATE_READY:
        // 启动后的后台检查抓到了新版本：在这里（UI 线程）弹确认框
        Log(L"收到更新就绪消息，开始弹确认框");
        updater::OfferPendingUpdate(h);
        Log(L"确认框已关闭");
        return 0;

    case WM_DESKBOX_CURSOR:
        if (g_input.Cursor()) ::SetCursor(g_input.Cursor());
        return 0;

    case WM_DESKBOX_QUICK_SYNC: {
        // 从桌面拖东西进盒子后松手：立刻搬（桌面被选中的图标就是刚拖的东西）
        Box* b = app.Config().Find((int)wp);
        bool moved = b && app.DropSelectionInto(*b);
        app.SetDropHover(0);
        if (!moved) app.QuickSync();          // 兜底：不是桌面图标（比如从资源管理器窗口拖来的）
        else        app.Canvas().Paint(true);
        return 0;
    }

    case WM_DESKBOX_BOXMENU:
        g_input.ShowBoxMenu((int)wp, CursorPos());
        return 0;

    case WM_DESKBOX_ICONMENU:
        g_input.ShowIconMenu((int)wp, (int)(short)LOWORD(lp), CursorPos());
        return 0;

    case WM_DESKBOX_KEYACTION: {
        int act = (int)wp;
        if (act == 1)      app.ReleaseSelectionToDesktop();          // Delete
        else if (act == 2) app.SelectAllInBox(app.Config().selBox);  // Ctrl+A
        else if (act == 3) app.MoveSelection((short)LOWORD(lp), (short)HIWORD(lp));
        else if (act == 4) app.ClearSelection();                     // Esc
        return 0;
    }

    case WM_DESKBOX_DRAGEND: {
        Box* b = app.Config().Find((int)wp);
        if (b) {
            app.SnapBox(*b);                 // 只有松手那一刻才吸附屏幕边缘
            // 注意：这里不调 LayoutBox。用户手拉的尺寸必须保住，不能被"自动贴高度"弹回去
            app.Save();
            app.Canvas().Paint(true);
        }
        app.SyncWithDesktop();               // 立刻认领可能拖进盒子的图标
        return 0;
    }

    case WM_DESKBOX_TRAY: {
        UINT ev = LOWORD(lp);
        if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) ShowTrayMenu(h);
        else if (ev == WM_LBUTTONDBLCLK) app.NewBox(CursorPos());
        return 0;
    }

    case WM_DISPLAYCHANGE:
        // 分辨率/显示器变了：跑到不存在的屏幕上的盒子会被拉回主屏工作区
        app.EnsureBoxesVisible();
        app.Canvas().Paint(true);
        return 0;

    case WM_QUERYENDSESSION:
        app.Save();
        return TRUE;

    case WM_CLOSE:
        DestroyWindow(h);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ---------------------------------------------------------------- 命令行工具模式
// DeskBox.exe --dump                     列出桌面图标名称与坐标
// DeskBox.exe --set-pos "名称" x y       把某个图标移动到指定坐标
// 返回 -1 表示没有命令行任务，继续正常启动
static int RunCommandLine() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc < 2) return -1;

    std::wstring cmd = argv[1];
    bool iconCmd = (cmd == L"--dump" || cmd == L"--set-pos");
    bool cfgCmd  = (cmd == L"--boxes" || cmd == L"--new-box" || cmd == L"--toggle" ||
                    cmd == L"--del" || cmd == L"--assign" || cmd == L"--add-lnk" ||
                    cmd == L"--autostart" || cmd == L"--adopt" || cmd == L"--return-all" ||
                    cmd == L"--restore-all" || cmd == L"--front" || cmd == L"--back" ||
                    cmd == L"--view" || cmd == L"--detach-all" ||
                    cmd == L"--tab" || cmd == L"--tab-add" || cmd == L"--tab-del" ||
                    cmd == L"--rule" || cmd == L"--sort" ||
                    cmd == L"--map" || cmd == L"--unmap" ||
                    cmd == L"--iconsize" || cmd == L"--sortmode" || cmd == L"--viewall" ||
                    cmd == L"--theme" || cmd == L"--autosort" || cmd == L"--autosort-now" ||
                    cmd == L"--backup" || cmd == L"--snap" || cmd == L"--ensure-visible" ||
                    cmd == L"--multidrop" || cmd == L"--rubber" || cmd == L"--delsel" ||
                    cmd == L"--movesel" ||
                    cmd == L"--copyout" || cmd == L"--rename" ||
                    cmd == L"--desktop-check" ||
                    cmd == L"--glass" || cmd == L"--glass-all" ||
                    cmd == L"--recent");
    bool renderCmd = (cmd == L"--render");

    // 关于 / 在线更新：不需要读配置，插在最前面处理
    if (cmd == L"--version") {
        AttachConsole(ATTACH_PARENT_PROCESS);
        HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
        std::string s = WToUtf8(std::wstring(kAppVendor) + L"  " + kAppTitle + L"\r\n版本 " +
                                kAppVersion + L"\r\n官网 " + kAppWebsite + L"\r\n");
        DWORD n = 0;
        if (o && o != INVALID_HANDLE_VALUE) WriteFile(o, s.data(), (DWORD)s.size(), &n, nullptr);
        LocalFree(argv);
        return 0;
    }
    if (cmd == L"--track-test") {
        AttachConsole(ATTACH_PARENT_PROCESS);
        HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
        bool ok = updater::TrackSync(argc >= 3 ? argv[2] : L"start");
        std::string s = ok ? "统计上报已发出（HTTP 成功）\r\n" : "统计上报失败（网络或服务器问题）\r\n";
        DWORD n = 0;
        if (o && o != INVALID_HANDLE_VALUE) WriteFile(o, s.data(), (DWORD)s.size(), &n, nullptr);
        LocalFree(argv);
        return ok ? 0 : 4;
    }
    if (cmd == L"--check-update") {
        AttachConsole(ATTACH_PARENT_PROCESS);
        HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
        auto put = [&](const std::wstring& t) {
            std::string u = WToUtf8(t);
            DWORD n = 0;
            if (o && o != INVALID_HANDLE_VALUE) WriteFile(o, u.data(), (DWORD)u.size(), &n, nullptr);
        };
        put(L"检查地址: " + updater::EffectiveUrl() + L"\r\n");
        updater::Info info = updater::Check();
        if (!info.error.empty()) {
            put(L"检查失败: " + info.error + L"\r\n");
            LocalFree(argv);
            return 4;
        }
        put(L"本机版本: " + std::wstring(kAppVersion) + L"\r\n");
        put(L"线上版本: " + info.version + L"\r\n");
        int c = updater::CompareVersion(info.version, kAppVersion);
        put(c > 0 ? L"结果: 有新版本\r\n" : (c == 0 ? L"结果: 已是最新\r\n" : L"结果: 本机更新\r\n"));
        if (!info.url.empty())   put(L"下载地址: " + info.url + L"\r\n");
        if (!info.notes.empty()) put(L"更新说明: " + info.notes + L"\r\n");
        LocalFree(argv);
        return c > 0 ? 0 : 1;
    }
    if (cmd == L"--icon-test" && argc >= 4) {
        // 自测用：把某个文件/快捷方式解析出的图标存成 PNG，检查图标取对没有
        AttachConsole(ATTACH_PARENT_PROCESS);
        Gdiplus::GdiplusStartupInput gsi;
        ULONG_PTR tok = 0;
        bool ok = false;
        if (Gdiplus::GdiplusStartup(&tok, &gsi, nullptr) == Gdiplus::Ok) {
            {
                IconCache cache;
                Gdiplus::Bitmap* bmp = cache.Get(argv[2]);
                if (bmp) {
                    CLSID clsid;
                    UINT num = 0, size = 0;
                    Gdiplus::GetImageEncodersSize(&num, &size);
                    if (size) {
                        std::vector<BYTE> buf(size);
                        auto* info = (Gdiplus::ImageCodecInfo*)buf.data();
                        Gdiplus::GetImageEncoders(num, size, info);
                        for (UINT i = 0; i < num; ++i)
                            if (wcscmp(info[i].MimeType, L"image/png") == 0) { clsid = info[i].Clsid; break; }
                        Gdiplus::Bitmap out(bmp->GetWidth(), bmp->GetHeight(), PixelFormat32bppARGB);
                        {
                            Gdiplus::Graphics g(&out);
                            g.DrawImage(bmp, 0, 0, bmp->GetWidth(), bmp->GetHeight());
                        }
                        ok = out.Save(argv[3], &clsid, nullptr) == Gdiplus::Ok;
                    }
                }
            }
            Gdiplus::GdiplusShutdown(tok);
        }
        HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
        std::string s = WToUtf8(ok ? (std::wstring(L"图标已导出: ") + argv[3] + L"\r\n")
                                   : std::wstring(L"图标解析失败\r\n"));
        DWORD n = 0;
        if (o && o != INVALID_HANDLE_VALUE) WriteFile(o, s.data(), (DWORD)s.size(), &n, nullptr);
        LocalFree(argv);
        return ok ? 0 : 4;
    }
    if (cmd == L"--feedback-open") {
        // 自测用：和点「软件反馈」按钮一样，真的用默认浏览器打开
        updater::OpenFeedback(nullptr);
        LocalFree(argv);
        return 0;
    }
    if (cmd == L"--feedback-url") {
        // 自测用：打印「软件反馈」实际打开的地址
        AttachConsole(ATTACH_PARENT_PROCESS);
        std::string s = WToUtf8(updater::FeedbackUrl() + L"\r\n");
        HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD n = 0;
        if (o && o != INVALID_HANDLE_VALUE) WriteFile(o, s.data(), (DWORD)s.size(), &n, nullptr);
        LocalFree(argv);
        return 0;
    }
    if ((cmd == L"--about-render" || cmd == L"--about-shot") && argc >= 3) {
        AttachConsole(ATTACH_PARENT_PROCESS);
        bool ok = (cmd == L"--about-shot") ? updater::CaptureAboutPng(argv[2])
                                           : updater::RenderAboutPng(argv[2]);
        HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
        std::string s = WToUtf8(ok ? (std::wstring(L"已渲染关于窗口: ") + argv[2] + L"\r\n")
                                   : std::wstring(L"渲染失败\r\n"));
        DWORD n = 0;
        if (o && o != INVALID_HANDLE_VALUE) WriteFile(o, s.data(), (DWORD)s.size(), &n, nullptr);
        LocalFree(argv);
        return ok ? 0 : 4;
    }
    if (cmd == L"--replace-after" && argc >= 5) {
        // 更新助手模式：等 --replace-after 的 pid 退出，然后替换并重启（无窗口）
        unsigned long pid = (unsigned long)_wtoi(argv[2]);
        int rc2 = updater::WaitAndReplace(pid, argv[3], argv[4]);
        LocalFree(argv);
        return rc2;
    }
    if (cmd == L"--about-show") {          // 直接弹出关于窗口（屏幕上真实居中，自测也能用）
        updater::ShowAbout(nullptr);
        LocalFree(argv);
        return 0;
    }
    if (cmd == L"--apply-update" && argc >= 3) {
        // 把已经下好的更新包应用到自身（本进程随即退出，由替换脚本负责拷贝与重启）
        AttachConsole(ATTACH_PARENT_PROCESS);
        HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
        std::wstring err;
        bool ok = updater::ApplyAndRestart(argv[2], err);
        std::string s = WToUtf8(ok ? std::wstring(L"已启动更新替换，本进程退出\r\n")
                                   : (L"应用更新失败: " + err + L"\r\n"));
        DWORD n = 0;
        if (o && o != INVALID_HANDLE_VALUE) WriteFile(o, s.data(), (DWORD)s.size(), &n, nullptr);
        LocalFree(argv);
        return ok ? 0 : 4;
    }
    if (cmd == L"--download-update" && argc >= 4) {
        // 手动把更新包下到指定文件（也可用来验证下载链路）
        AttachConsole(ATTACH_PARENT_PROCESS);
        HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
        auto put = [&](const std::wstring& t) {
            std::string u = WToUtf8(t);
            DWORD n = 0;
            if (o && o != INVALID_HANDLE_VALUE) WriteFile(o, u.data(), (DWORD)u.size(), &n, nullptr);
        };
        std::wstring saved, err;
        bool ok = updater::DownloadTo(argv[2], argv[3], saved, err);
        put(ok ? (L"已下载: " + saved + L"\r\n") : (L"下载失败: " + err + L"\r\n"));
        LocalFree(argv);
        return ok ? 0 : 4;
    }

    if (!iconCmd && !cfgCmd && !renderCmd) { LocalFree(argv); return -1; }

    AttachConsole(ATTACH_PARENT_PROCESS);
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    auto write = [&](const std::wstring& s) {
        if (out && out != INVALID_HANDLE_VALUE) {
            std::string u = WToUtf8(s);
            DWORD n = 0;
            WriteFile(out, u.data(), (DWORD)u.size(), &n, nullptr);
        }
    };

    // ---------------- 离屏渲染（完全不接触屏幕，用于无干扰检查外观）
    if (renderCmd) {
        Gdiplus::GdiplusStartupInput gsi;
        ULONG_PTR tok = 0;
        bool ok = false;
        if (Gdiplus::GdiplusStartup(&tok, &gsi, nullptr) == Gdiplus::Ok) {
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            {   // 图标位图必须在本作用域结束时（GdiplusShutdown 之前）释放，
                // 否则 Bitmap 析构会访问已经卸载的 GDI+ 库，进程退出时崩 0xC0000005
            AppConfig cfg;
            LoadConfig(cfg);
            LoadNotesInto(cfg);   // 文字盒子的便签内容
            FillMappedIcons(cfg); // 映射盒子的文件夹内容
            InitSystemMetrics(cfg);
            kCellW = cfg.cellW; kCellH = cfg.cellH; kIconSize = cfg.iconSize;
            // 第 6 个参数 guides：把第 2 个盒子当作"正在被拖"，画出它和第 1 个盒子的对齐辅助线
            if (argc >= 6 && lstrcmpW(argv[5], L"guides") == 0 && cfg.boxes.size() >= 2) {
                App& a = App::Get();
                a.Config() = cfg;
                RECT nr = cfg.boxes[1].rc;
                a.SnapToGuides(nr, cfg.boxes[1].id, 8);
                cfg.alignLines = a.Config().alignLines;
            }
            // 第 6 个参数 multi：模拟"选中 3 个后拖其中一个"，检查右上角的批量徽标
            if (argc >= 6 && lstrcmpW(argv[5], L"multi") == 0 && cfg.boxes.size() >= 1 &&
                cfg.boxes[0].icons.size() >= 3) {
                cfg.dragBox = cfg.boxes[0].id;
                cfg.dragIdx = 0;
                cfg.selBox  = cfg.boxes[0].id;
                cfg.selIdx  = { 0, 1, 2 };
                cfg.dragPt  = POINT{ cfg.boxes[0].rc.left + 120, cfg.boxes[0].rc.top + 140 };
            }
            // 第 6 个参数 rubber：画出"正在框选"的矩形和命中的选中态
            if (argc >= 6 && lstrcmpW(argv[5], L"rubber") == 0 && cfg.boxes.size() >= 1) {
                Box& b0 = cfg.boxes[0];
                cfg.rubber = true;
                cfg.rubberRc = RECT{ b0.rc.left + 6, b0.rc.top + 36,
                                     b0.rc.left + 250, b0.rc.top + 200 };
                App& a = App::Get();
                a.Config() = cfg;
                a.RubberSelect(b0.id, cfg.rubberRc, false);
                cfg.selBox = a.Config().selBox;
                cfg.selIdx = a.Config().selIdx;
            }
            IconCache ic;
            const wchar_t* out = (argc >= 3) ? argv[2] : L"render.png";
            int w = (argc >= 4) ? _wtoi(argv[3]) : 0;
            int h = (argc >= 5) ? _wtoi(argv[4]) : 0;
            // 不做任何尺寸贴合的"美化"：渲染结果要等于用户实际看到的样子
            // 可选第 6 个参数：demo = 前两个图标画成选中态；drag = 正在被拖出的图标；
            //                  drop = 文件正拖到盒子上（悬停高亮 + 变淡）
            int hoverId = 0, hoverCell = -1;
            if (argc >= 6 && cfg.boxes.size() > 0) {
                Box& b0 = cfg.boxes[0];
                if (lstrcmpW(argv[5], L"drag") == 0 && b0.icons.size() > 1) {
                    cfg.dragBox = b0.id;
                    cfg.dragIdx = 1;
                    cfg.dragPt  = { b0.rc.right + 40, b0.rc.top + 90 };
                } else if (lstrcmpW(argv[5], L"drop") == 0) {
                    hoverId = b0.id;
                    hoverCell = b0.icons.size() > 2 ? 2 : 0;
                } else if (lstrcmpW(argv[5], L"multi") == 0 ||
                           lstrcmpW(argv[5], L"guides") == 0 ||
                           lstrcmpW(argv[5], L"rubber") == 0) {
                    // 这两个模式自己已经设好选中/拖拽状态，别覆盖
                } else {
                    cfg.selBox = b0.id;
                    cfg.selIdx.clear();
                    cfg.selIdx.push_back(0);
                    if (b0.icons.size() > 2) cfg.selIdx.push_back(2);
                }
            }
            ok = Overlay::RenderToPng(cfg, out, w, h, &ic, hoverId, hoverCell);
            }
            CoUninitialize();
            GlassRelease();          // 毛玻璃底图也要在 GDI+ 卸载前释放
            Gdiplus::GdiplusShutdown(tok);
        }
        write(ok ? (std::wstring(L"已渲染: ") + (argc >= 3 ? argv[2] : L"render.png") + L"\r\n")
                 : std::wstring(L"渲染失败\r\n"));
        LocalFree(argv);
        return ok ? 0 : 5;
    }

    // ---------------- 配置类命令（程序退出状态下使用）
    if (cfgCmd) {
        AppConfig cfg;
        LoadConfig(cfg);
        FillMappedIcons(cfg);      // 映射盒子按目录补图标，--boxes 才看得到数量
        InitSystemMetrics(cfg);    // 格子/图标尺寸档位归一到合法值
        kCellW = cfg.cellW; kCellH = cfg.cellH; kIconSize = cfg.iconSize;
        int rc = 0;

        if (cmd == L"--return-all") {
            App& a = App::Get();
            a.Config() = cfg;
            a.ReturnAllToDesktop();
            cfg = a.Config();
            SaveConfig(cfg);
            write(L"已把盒内文件全部搬回桌面（记录保留）\r\n");
        } else if (cmd == L"--restore-all") {
            App& a = App::Get();
            a.Config() = cfg;
            a.RestoreFromDesktop();
            cfg = a.Config();
            SaveConfig(cfg);
            write(L"已把记录里的文件搬回各自盒子\r\n");
        } else if (cmd == L"--adopt" && argc >= 4) {
            Box* b = cfg.Find(_wtoi(argv[2]));
            if (!b) { write(L"没有这个盒子\r\n"); rc = 3; }
            else {
                std::wstring src = argv[3];
                std::wstring dir = ConfigDir() + L"\\boxes";
                CreateDirectoryW(dir.c_str(), nullptr);
                dir += L"\\b" + std::to_wstring(b->id);
                CreateDirectoryW(dir.c_str(), nullptr);

                const wchar_t* f = src.find_last_of(L"\\/") != std::wstring::npos
                                 ? src.c_str() + src.find_last_of(L"\\/") + 1 : src.c_str();
                std::wstring dst = dir + L"\\" + (f && *f ? f : L"item");
                if (MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_COPY_ALLOWED)) {
                    b->icons.push_back(dst);
                    SaveConfig(cfg);
                    write(L"已搬入: " + dst + L"\r\n");
                } else {
                    wchar_t eb[128];
                    swprintf_s(eb, L"移动失败 err=%lu\r\n", GetLastError());
                    write(eb);
                    rc = 6;
                }
            }
        } else if (cmd == L"--autostart") {
            bool on = (argc >= 3) && (lstrcmpW(argv[2], L"on") == 0);
            bool ok2 = App::ApplyAutoStart(on);
            cfg.autostart = on ? 1 : 0;
            SaveConfig(cfg);
            write(ok2 ? (on ? L"开机自启：已开启\r\n" : L"开机自启：已关闭\r\n")
                      : L"开机自启：写入注册表失败\r\n");
            rc = ok2 ? 0 : 4;
        } else if (cmd == L"--iconsize" && argc >= 3) {
            int idx = _wtoi(argv[2]);
            if (idx < 0) idx = 0;
            if (idx > 3) idx = 3;
            static const int kP[4][3] = {{66,76,40},{78,88,48},{92,104,62},{108,122,76}};
            cfg.cellW = S(kP[idx][0]);
            cfg.cellH = S(kP[idx][1]);
            cfg.iconSize = S(kP[idx][2]);
            for (auto& b : cfg.boxes) { b.scroll = 0; }
            SaveConfig(cfg);
            wchar_t m[160];
            swprintf_s(m, L"图标大小已设为档位 %d（格子 %dx%d，图标 %d）\r\n", idx, cfg.cellW, cfg.cellH, cfg.iconSize);
            write(m);
        } else if (cmd == L"--sortmode" && argc >= 4) {
            int id = _wtoi(argv[2]);
            int mode = _wtoi(argv[3]);
            Box* b = cfg.Find(id);
            if (!b) { write(L"没有这个盒子\r\n"); rc = 3; }
            else {
                b->scroll = 0;
                SortIconsInBox(*b, mode);
                SaveConfig(cfg);
                wchar_t m[128];
                swprintf_s(m, L"盒子 %d 已按方式 %d 排序，共 %d 项\r\n", id, mode, (int)b->icons.size());
                write(m);
                for (auto& ic : b->icons) write(L"  " + std::wstring(PathFindFileNameW(ic.c_str())) + L"\r\n");
            }
        } else if (cmd == L"--viewall" && argc >= 3) {
            int v = (lstrcmpW(argv[2], L"list") == 0) ? 1 : 0;
            int n = 0;
            for (auto& b : cfg.boxes) if (b.HasIcons()) { b.view = v; b.scroll = 0; ++n; }
            SaveConfig(cfg);
            wchar_t m[96];
            swprintf_s(m, L"已把 %d 个盒子切成 %s 视图\r\n", n, v ? L"列表" : L"图标");
            write(m);
        } else if (cmd == L"--recent") {
            write(L"最近使用：\r\n");
            for (auto& r : cfg.recent) write(L"  " + r + L"\r\n");
            if (cfg.recent.empty()) write(L"  （空）\r\n");
        } else if (cmd == L"--multidrop" && argc >= 5) {
            // --multidrop <源盒> <目标盒,0=桌面> <逗号分隔的序号>
            int srcId = _wtoi(argv[2]), dstId = _wtoi(argv[3]);
            std::vector<int> idxs;
            std::wstring list = argv[4];
            size_t p = 0;
            while (p < list.size()) {
                size_t q = list.find(L',', p);
                std::wstring one = list.substr(p, (q == std::wstring::npos) ? std::wstring::npos : q - p);
                if (!one.empty()) idxs.push_back(_wtoi(one.c_str()));
                if (q == std::wstring::npos) break;
                p = q + 1;
            }
            std::sort(idxs.begin(), idxs.end());
            Box* sb = cfg.Find(srcId);
            if (!sb || idxs.empty()) { write(L"参数不对\r\n"); rc = 3; }
            else {
                App& a = App::Get();
                a.Config() = cfg;
                POINT pt;
                if (dstId == 0) {
                    pt = POINT{ 1600, 900 };             // 桌面上的落点（故意取在盒子外）
                } else {
                    Box* db = cfg.Find(dstId);
                    if (!db) { write(L"目标盒子不存在\r\n"); LocalFree(argv); return 3; }
                    pt = POINT{ db->rc.left + 60, db->rc.top + kHeaderHeight + 40 };
                }
                a.Config().selBox = srcId;
                a.Config().selIdx = idxs;
                a.DropIconMulti(srcId, idxs, pt);
                cfg = a.Config();
                SaveConfig(cfg);
                for (auto& b : cfg.boxes) {
                    wchar_t m[160];
                    swprintf_s(m, L"  盒子 %d「%ls」剩 %d 个\r\n", b.id, b.name.c_str(), (int)b.icons.size());
                    write(m);
                }
            }
        } else if (cmd == L"--rubber" && argc >= 4) {
            // --rubber <盒> "x1,y1,x2,y2" 模拟框选，打印选中结果
            int id = _wtoi(argv[2]);
            int v[4] = {0, 0, 0, 0};
            swscanf_s(argv[3], L"%d,%d,%d,%d", &v[0], &v[1], &v[2], &v[3]);
            App& a = App::Get();
            a.Config() = cfg;
            RECT r = { v[0], v[1], v[2], v[3] };
            a.RubberSelect(id, r, false);
            Box* b = cfg.Find(id);
            std::wstring line = L"选中 " + std::to_wstring(a.SelectionCount()) + L" 个 [下标:";
            for (int i : a.Config().selIdx) line += L" " + std::to_wstring(i);
            line += L" ]:";
            if (b) for (int i : a.Config().selIdx) {
                if (i >= 0 && i < (int)b->icons.size()) line += std::wstring(L" ") + PathFindFileNameW(b->icons[i].c_str());
            }
            write(line + L"\r\n");
        } else if (cmd == L"--delsel" && argc >= 4) {
            // --delsel <盒> "0,1" 设好选中后走一次"批量放回桌面"
            int id = _wtoi(argv[2]);
            App& a = App::Get();
            a.Config() = cfg;
            a.Config().selBox = id;
            a.Config().selIdx.clear();
            std::wstring list = argv[3];
            size_t p2 = 0;
            while (p2 < list.size()) {
                size_t q2 = list.find(L',', p2);
                std::wstring one = list.substr(p2, (q2 == std::wstring::npos) ? std::wstring::npos : q2 - p2);
                if (!one.empty()) a.Config().selIdx.push_back(_wtoi(one.c_str()));
                if (q2 == std::wstring::npos) break;
                p2 = q2 + 1;
            }
            a.ReleaseSelectionToDesktop();
            cfg = a.Config();
            SaveConfig(cfg);
            for (auto& bb : cfg.boxes) {
                wchar_t m[160];
                swprintf_s(m, L"  盒子 %d「%ls」剩 %d 个\r\n", bb.id, bb.name.c_str(), (int)bb.icons.size());
                write(m);
            }
        } else if (cmd == L"--movesel" && argc >= 6) {
            // --movesel <盒> <起止下标> <dx> <dy> 模拟方向键
            int id = _wtoi(argv[2]), start = _wtoi(argv[3]);
            App& a = App::Get();
            a.Config() = cfg;
            a.Config().selBox = id;
            a.Config().selIdx.clear();
            a.Config().selIdx.push_back(start);
            a.MoveSelection(_wtoi(argv[4]), _wtoi(argv[5]));
            wchar_t m[96];
            swprintf_s(m, L"方向键 (%d,%d) -> 焦点下标 %d\r\n", _wtoi(argv[4]), _wtoi(argv[5]),
                       a.Config().selIdx.empty() ? -1 : a.Config().selIdx[0]);
            write(m);
        } else if (cmd == L"--copyout" && argc >= 4) {
            // --copyout <盒> <下标> 模拟 Ctrl+拖出：复制一份到桌面，原文件留在盒子
            int id = _wtoi(argv[2]), idx = _wtoi(argv[3]);
            App& a = App::Get();
            a.Config() = cfg;
            Box* b = a.Config().Find(id);
            bool ok2 = b && a.ReleaseIcon(*b, idx, POINT{-200000, -200000}, true);
            cfg = a.Config();
            SaveConfig(cfg);
            write(ok2 ? L"复制到桌面完成\r\n" : L"复制失败\r\n");
        } else if (cmd == L"--rename" && argc >= 5) {
            // --rename <盒> <下标> "新文件名"
            int id = _wtoi(argv[2]), idx = _wtoi(argv[3]);
            App& a = App::Get();
            a.Config() = cfg;
            Box* b = a.Config().Find(id);
            std::wstring name = argv[4];
            if (b && idx >= 0 && idx < (int)b->icons.size()) {
                std::wstring full = b->icons[idx];
                std::wstring dir = full.substr(0, full.find_last_of(L'\\'));
                std::wstring target = dir + L"\\" + name;
                BOOL ok3 = MoveFileExW(full.c_str(), target.c_str(), 0);
                if (ok3) a.RenameIconPath(id, idx, target);
                cfg = a.Config();
                SaveConfig(cfg);
                write(ok3 ? L"重命名成功\r\n" : L"重命名失败\r\n");
            } else write(L"参数不对\r\n");
        } else if (cmd == L"--desktop-check") {
            // 自测用：只打印"当前会用哪个桌面目录"，不搬任何文件
            write(L"桌面目录 = " + App::Get().DesktopDir() + L"\r\n");
        } else if (cmd == L"--snap" && argc >= 5) {
            // 模拟"拖这个盒子到某处"：走一次对齐吸附，打印最终位置和辅助线数量
            int id = _wtoi(argv[2]);
            int x = _wtoi(argv[3]), y = _wtoi(argv[4]);
            Box* b = cfg.Find(id);
            if (!b) { write(L"没有这个盒子\r\n"); rc = 3; }
            else {
                App& a = App::Get();
                a.Config() = cfg;
                RECT nr = b->rc;
                OffsetRect(&nr, x - nr.left, y - nr.top);
                a.SnapToGuides(nr, id, 8);
                cfg = a.Config();
                Box* b2 = cfg.Find(id);
                b2->rc = nr;
                SaveConfig(cfg);
                wchar_t m[200];
                swprintf_s(m, L"吸附后位置 (%d,%d)，辅助线 %d 条\r\n",
                           (int)nr.left, (int)nr.top, (int)cfg.alignLines.size());
                write(m);
            }
        } else if (cmd == L"--ensure-visible") {
            App& a = App::Get();
            a.Config() = cfg;
            a.EnsureBoxesVisible();
            cfg = a.Config();
            SaveConfig(cfg);
            write(L"已把屏幕外的盒子挪回可见工作区\r\n");
            for (auto& b : cfg.boxes) {
                wchar_t m[160];
                swprintf_s(m, L"  盒子 %d (%d,%d) %dx%d\r\n", b.id, (int)b.rc.left, (int)b.rc.top,
                           (int)RectW(b.rc), (int)RectH(b.rc));
                write(m);
            }
        } else if (cmd == L"--glass" && argc >= 4) {
            int id = _wtoi(argv[2]);
            int on = _wtoi(argv[3]) ? 1 : 0;
            Box* b = cfg.Find(id);
            if (!b) { write(L"没有这个盒子\r\n"); rc = 4; }
            else {
                b->glass = on;
                SaveConfig(cfg);
                write(on ? L"盒子已改成毛玻璃外观\r\n" : L"盒子已改回纯色外观\r\n");
            }
        } else if (cmd == L"--glass-all" && argc >= 3) {
            int on = _wtoi(argv[2]) ? 1 : 0;
            for (auto& b : cfg.boxes) b.glass = on;
            SaveConfig(cfg);
            write(on ? L"全部盒子已改成毛玻璃外观\r\n" : L"全部盒子已改回纯色外观\r\n");
        } else if (cmd == L"--theme" && argc >= 3) {
            int idx = _wtoi(argv[2]);
            if (idx < 0) idx = 0;
            if (idx >= kThemeColorCount) idx = kThemeColorCount - 1;
            for (auto& b : cfg.boxes) b.color = kThemeColors[idx].rgb;
            SaveConfig(cfg);
            write(L"已把「" + std::wstring(kThemeColors[idx].name) + L"」套到全部盒子\r\n");
        } else if (cmd == L"--autosort") {
            bool on = (argc >= 3) && (lstrcmpW(argv[2], L"on") == 0);
            cfg.autosort = on ? 1 : 0;
            SaveConfig(cfg);
            write(on ? L"自动整理：已开启\r\n" : L"自动整理：已关闭\r\n");
        } else if (cmd == L"--autosort-now") {
            // 命令行版自动整理：直接扫桌面目录，等价于程序里定时那一下
            App& a = App::Get();
            a.Config() = cfg;
            int n = a.AutoSortDesktop();
            cfg = a.Config();
            SaveConfig(cfg);
            wchar_t m[128];
            swprintf_s(m, L"自动整理搬进了 %d 个文件\r\n", n);
            write(m);
            if (n > 0) for (auto& b : cfg.boxes) {
                swprintf_s(m, L"  盒子 %d「%ls」现在 %d 个\r\n", b.id, b.name.c_str(), (int)b.icons.size());
                write(m);
            }
        } else if (cmd == L"--backup") {
            App& a = App::Get();
            a.Config() = cfg;
            a.BackupDaily();
            cfg = a.Config();
            write(L"已执行每日备份（配置目录下的 backups\\，留最近 7 份）\r\n");
            std::wstring cb = ConfigPath();
            size_t sl = cb.find_last_of(L"\\/");
            if (sl != std::wstring::npos) cb = cb.substr(0, sl) + L"\\backups\\deskbox-*.cfg";
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW(cb.c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do { write(L"  " + std::wstring(fd.cFileName) + L"\r\n"); } while (FindNextFileW(h, &fd));
                FindClose(h);
            } else write(L"  （没有备份文件）\r\n");
        } else if (cmd == L"--sort") {
            // 命令行版"按规则整理"：直接扫桌面目录（不连桌面窗口，方便自测）
            std::wstring desk;
            wchar_t ovs[MAX_PATH] = {0};
            if (GetEnvironmentVariableW(L"FEIZHUO_DESKBOX_DESKTOP", ovs, MAX_PATH) && ovs[0]) desk = ovs;
            else {
                wchar_t db[MAX_PATH] = {0};
                if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, db))) desk = db;
            }
            int moved = 0;
            WIN32_FIND_DATAW fd;
            HANDLE h = desk.empty() ? INVALID_HANDLE_VALUE
                                    : FindFirstFileW((desk + L"\\*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                std::vector<std::pair<std::wstring, std::wstring>> hits;   // 目标目录 + 源路径
                do {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    if (fd.cFileName[0] == L'.') continue;
                    std::wstring full = desk + L"\\" + fd.cFileName;
                    std::wstring nm = fd.cFileName;
                    size_t dot = nm.find_last_of(L'.');
                    if (dot != std::wstring::npos && dot > 0) nm = nm.substr(0, dot);
                    for (auto& b : cfg.boxes) {
                        if (b.IsText() || b.rule.empty()) continue;
                        if (RuleMatchesPath(b.rule, full, nm)) {
                            hits.push_back({BoxDirPath(b.id), full});
                            break;
                        }
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);

                for (auto& hh : hits) {
                    const wchar_t* f = hh.second.c_str() + hh.second.find_last_of(L'\\') + 1;
                    std::wstring dst = hh.first + L"\\" + f;
                    if (MoveFileExW(hh.second.c_str(), dst.c_str(), 0)) ++moved;
                }
                // 搬完把归属写回配置
                for (auto& b : cfg.boxes) {
                    std::wstring dir = BoxDirPath(b.id);
                    if (dir.empty()) continue;
                    WIN32_FIND_DATAW f2;
                    HANDLE h2 = FindFirstFileW((dir + L"\\*").c_str(), &f2);
                    if (h2 == INVALID_HANDLE_VALUE) continue;
                    do {
                        if (f2.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                        if (lstrcmpiW(f2.cFileName, L"note.txt") == 0) continue;
                        std::wstring full = dir + L"\\" + f2.cFileName;
                        if (std::find(b.icons.begin(), b.icons.end(), full) == b.icons.end())
                            b.icons.push_back(full);
                    } while (FindNextFileW(h2, &f2));
                    FindClose(h2);
                }
                SaveConfig(cfg);
            }
            write(L"按规则整理完成，搬动 " + std::to_wstring(moved) + L" 个文件\r\n");
        } else if (cmd == L"--map" && argc >= 4) {
            Box* b = cfg.Find(_wtoi(argv[2]));
            std::wstring p = argv[3];
            if (!b) { write(L"没有这个盒子\r\n"); rc = 3; }
            else if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) {
                write(L"路径不存在\r\n"); rc = 4;
            } else {
                b->path = p;
                b->icons.clear();
                int n = 0;
                WIN32_FIND_DATAW fd;
                HANDLE h = FindFirstFileW((p + L"\\*").c_str(), &fd);
                if (h != INVALID_HANDLE_VALUE) {
                    do {
                        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                        if (fd.cFileName[0] == L'.') continue;
                        b->icons.push_back(p + L"\\" + fd.cFileName);
                        ++n;
                    } while (FindNextFileW(h, &fd));
                    FindClose(h);
                }
                SaveConfig(cfg);
                write(L"已映射，扫描到 " + std::to_wstring(n) + L" 个文件\r\n");
            }
        } else if (cmd == L"--unmap" && argc >= 3) {
            Box* b = cfg.Find(_wtoi(argv[2]));
            if (!b) { write(L"没有这个盒子\r\n"); rc = 3; }
            else {
                b->path.clear();
                b->hist.clear();
                b->histPos = -1;
                b->icons.clear();
                SaveConfig(cfg);
                write(L"已取消映射\r\n");
            }
        } else if (cmd == L"--rule" && argc >= 4) {
            Box* b = cfg.Find(_wtoi(argv[2]));
            if (!b) { write(L"没有这个盒子\r\n"); rc = 3; }
            else {
                b->rule = argv[3];
                SaveConfig(cfg);
                write(L"已设置规则: " + b->rule + L"\r\n");
            }
        } else if (cmd == L"--tab" && argc >= 4) {
            Box* b = cfg.Find(_wtoi(argv[2]));
            int t = _wtoi(argv[3]);
            if (!b || !b->IsMulti()) { write(L"这个盒子不是多标签盒子\r\n"); rc = 3; }
            else if (t < 0 || t >= b->TabCount()) { write(L"标签序号超出范围\r\n"); rc = 3; }
            else {
                b->LoadTab(t);
                SaveConfig(cfg);
                write(L"已切到标签 " + b->tabNames[t] + L"\r\n");
            }
        } else if (cmd == L"--tab-add" && argc >= 3) {
            Box* b = cfg.Find(_wtoi(argv[2]));
            if (!b) { write(L"没有这个盒子\r\n"); rc = 3; }
            else {
                b->AddTab(std::wstring());
                SaveConfig(cfg);
                write(L"已新增标签，共 " + std::to_wstring(b->TabCount()) + L" 个\r\n");
            }
        } else if (cmd == L"--tab-del" && argc >= 4) {
            Box* b = cfg.Find(_wtoi(argv[2]));
            int t = _wtoi(argv[3]);
            if (!b || !b->IsMulti()) { write(L"这个盒子不是多标签盒子\r\n"); rc = 3; }
            else if (t < 0 || t >= b->TabCount()) { write(L"标签序号超出范围\r\n"); rc = 3; }
            else {
                b->LoadTab(t);
                b->icons.clear();     // 命令行只改结构，不动文件
                b->FlushTab();
                b->RemoveTab(t);
                SaveConfig(cfg);
                write(L"已删除该标签\r\n");
            }
        } else if (cmd == L"--view" && argc >= 4) {
            Box* b = cfg.Find(_wtoi(argv[2]));
            if (!b) { write(L"没有这个盒子\r\n"); rc = 3; }
            else {
                b->view = (lstrcmpiW(argv[3], L"list") == 0) ? 1 : 0;
                if (!b->collapsed) {
                    int need = b->NeededHeight((int)b->icons.size(), cfg.padding);
                    if (need < kHeaderHeight + cfg.padding * 2) need = kHeaderHeight + cfg.padding * 2;
                    if (b->view == 1 || RectH(b->rc) < need) b->rc.bottom = b->rc.top + need;
                }
                SaveConfig(cfg);
                write(b->view ? L"已切换为列表视图\r\n" : L"已切换为图标视图\r\n");
            }
        } else if (cmd == L"--front" && argc >= 3) {
            int id = _wtoi(argv[2]);
            Box* b = cfg.Find(id);
            if (!b) { write(L"没有这个盒子\r\n"); rc = 3; }
            else {
                Box tmp = *b;
                cfg.boxes.erase(std::remove_if(cfg.boxes.begin(), cfg.boxes.end(),
                                               [&](const Box& x) { return x.id == id; }),
                                cfg.boxes.end());
                cfg.boxes.push_back(tmp);
                SaveConfig(cfg);
                write(L"已置于顶层\r\n");
            }
        } else if (cmd == L"--back" && argc >= 3) {
            int id = _wtoi(argv[2]);
            Box* b = cfg.Find(id);
            if (!b) { write(L"没有这个盒子\r\n"); rc = 3; }
            else {
                Box tmp = *b;
                cfg.boxes.erase(std::remove_if(cfg.boxes.begin(), cfg.boxes.end(),
                                               [&](const Box& x) { return x.id == id; }),
                                cfg.boxes.end());
                cfg.boxes.insert(cfg.boxes.begin(), tmp);
                SaveConfig(cfg);
                write(L"已置于底层\r\n");
            }
        } else if (cmd == L"--detach-all") {
            App& a = App::Get();
            a.Config() = cfg;
            a.DetachAll();
            cfg = a.Config();
            SaveConfig(cfg);
            write(L"已把全部盒子的图标放回桌面\r\n");
        } else if (cmd == L"--boxes") {
            wchar_t buf[512];
            for (auto& b : cfg.boxes) {
                swprintf_s(buf, L"%d\t%ls\t(%d,%d,%d,%d)\t图标=%d\t锁定=%d\t折叠=%d\t视图=%ls\t层级=%d\t类型=%ls\t标签=%d/%d\r\n",
                           b.id, b.name.c_str(), (int)b.rc.left, (int)b.rc.top,
                           (int)RectW(b.rc), (int)RectH(b.rc), (int)b.icons.size(),
                           (int)b.locked, (int)b.collapsed,
                           b.IsList() ? L"列表" : L"图标",
                           (int)(&b - cfg.boxes.data()),
                           b.IsText() ? L"文字" : L"图标盒子",
                           b.IsMulti() ? b.activeTab + 1 : 0, b.IsMulti() ? b.TabCount() : 0);
                write(buf);
            }
            if (cfg.boxes.empty()) write(L"(没有盒子)\r\n");
        } else if (cmd == L"--new-box") {
            RECT wa = {0,0,2560,1440};
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
            int x = (RectW(wa) - kDefaultBoxW) / 2 + wa.left;
            int y = (RectH(wa) - kDefaultBoxH) / 2 + wa.top;
            if (argc >= 4) { x = _wtoi(argv[2]); y = _wtoi(argv[3]); }
            // 连续新建时错开，避免完全重叠
            for (int guard = 0; guard < 40; ++guard) {
                bool hit = false;
                for (auto& b : cfg.boxes)
                    if (abs(b.rc.left - x) < 24 && abs(b.rc.top - y) < 24) { hit = true; break; }
                if (!hit) break;
                x += 26; y += 26;
            }
            Box nb;
            nb.id    = cfg.NextId();
            nb.name  = L"盒子";
            nb.rc    = { x, y, x + kDefaultBoxW, y + kDefaultBoxH };
            nb.color = kThemeColors[0].rgb;
            nb.alpha = 70;
            cfg.boxes.push_back(nb);
            SaveConfig(cfg);
            wchar_t buf[256];
            swprintf_s(buf, L"已新建盒子 id=%d rect=(%d,%d,%d,%d)\r\n",
                       nb.id, x, y, kDefaultBoxW, kDefaultBoxH);
            write(buf);
        } else if (cmd == L"--toggle" && argc >= 3) {
            Box* b = cfg.Find(_wtoi(argv[2]));
            if (!b) { write(L"没有这个盒子\r\n"); rc = 3; }
            else { b->collapsed = !b->collapsed; SaveConfig(cfg); write(L"已切换折叠状态\r\n"); }
        } else if (cmd == L"--del" && argc >= 3) {
            int id = _wtoi(argv[2]);
            size_t before = cfg.boxes.size();
            cfg.boxes.erase(std::remove_if(cfg.boxes.begin(), cfg.boxes.end(),
                                           [&](const Box& b) { return b.id == id; }),
                            cfg.boxes.end());
            SaveConfig(cfg);
            if (before != cfg.boxes.size()) {
                // 删干净：便签文件先删，空目录才删得掉
                std::wstring dir = BoxDirPath(id);
                if (!dir.empty()) {
                    DeleteFileW((dir + L"\\note.txt").c_str());
                    RemoveDirectoryW(dir.c_str());
                }
            }
            write(before == cfg.boxes.size() ? L"没有这个盒子\r\n" : L"已删除盒子\r\n");
            if (before == cfg.boxes.size()) rc = 3;
        } else if (cmd == L"--assign" && argc >= 4) {
            std::wstring name = argv[2];
            Box* b = cfg.Find(_wtoi(argv[3]));
            if (!b) { write(L"没有这个盒子\r\n"); rc = 3; }
            else {
                if (std::find(b->icons.begin(), b->icons.end(), name) == b->icons.end())
                    b->icons.push_back(name);
                SaveConfig(cfg);
                write(L"已归入盒子\r\n");
            }
        } else if (cmd == L"--add-lnk" && argc >= 4) {
            Box* b = cfg.Find(_wtoi(argv[2]));
            if (!b) { write(L"没有这个盒子\r\n"); rc = 3; }
            else {
                std::wstring lnk, show;
                if (!CreateDesktopShortcut(argv[3], lnk, show)) { write(L"创建快捷方式失败\r\n"); rc = 4; }
                else {
                    if (std::find(b->icons.begin(), b->icons.end(), show) == b->icons.end())
                        b->icons.push_back(show);
                    SaveConfig(cfg);
                    write(L"已创建: " + lnk + L"\r\n");
                }
            }
        } else {
            write(L"用法: --boxes | --new-box [x y] | --toggle <id> | --del <id> | "
                  L"--assign \"名称\" <id> | --add-lnk <id> \"路径\" | --render <out.png> [宽 高] | "
                  L"--return-all | --restore-all\r\n");
            rc = 1;
        }
        LocalFree(argv);
        return rc;
    }

    DesktopIcons di;
    int rc = 0;
    if (!di.Attach() || !di.Refresh()) {
        write(L"无法访问桌面图标层\n");
        rc = 2;
    } else if (cmd == L"--dump") {
        wchar_t buf[256];
        for (auto& it : di.Items()) {
            swprintf_s(buf, L"%d\t%d\t%ls\r\n", it.pt.x, it.pt.y, it.name.c_str());
            write(buf);
        }
    } else if (argc >= 5) {
        std::wstring name = argv[2];
        POINT p = { _wtoi(argv[3]), _wtoi(argv[4]) };
        const DesktopItem* di2 = di.Find(name);
        if (!di2) { write(L"未找到图标: " + name + L"\n"); rc = 3; }
        else {
            di.SetItemPos(di2->index, p);
            di.Redraw();
            write(L"已移动 " + name + L"\n");
        }
    } else {
        write(L"用法: FeiZhuoDeskBox.exe --set-pos \"名称\" x y\n");
        rc = 1;
    }
    LocalFree(argv);
    return rc;
}

// ---------------------------------------------------------------- 入口
// 高 DPI：先声明 DPI 感知（坐标即真实像素），再按系统缩放比把全部像素常量放大。
// 环境变量 FEIZHUO_DESKBOX_SCALE=1.5 可强制指定，离屏渲染自测靠它验证高 DPI 效果。
static void SetupDpiAndScale() {
    {
        typedef BOOL (WINAPI *PFN_SetCtx)(HANDLE);
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        PFN_SetCtx fn = u32 ? (PFN_SetCtx)GetProcAddress(u32, "SetProcessDpiAwarenessContext") : nullptr;
        if (fn) fn((HANDLE)-4);       // PER_MONITOR_AWARE_V2
        else SetProcessDPIAware();
    }
    float s = 1.0f;
    HDC dc = GetDC(nullptr);
    if (dc) {
        int dpi = GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(nullptr, dc);
        if (dpi > 0) s = dpi / 96.0f;
    }
    wchar_t buf[32] = {0};
    if (GetEnvironmentVariableW(L"FEIZHUO_DESKBOX_SCALE", buf, 32) > 0) {
        float forced = (float)_wtof(buf);
        if (forced >= 1.0f && forced <= 3.0f) s = forced;
    }
    ApplyUiScale(s);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    SetupDpiAndScale();
    {
        int rc = RunCommandLine();
        if (rc >= 0) return rc;
    }

    // 单实例：如果旧实例还在（托盘常驻没退出），先让它退出再接管。
    // 否则用户双击新版本只会弹“已经在运行”，实际测的还是旧代码。
    {
        // 老版本（DeskBox.exe）用的是旧互斥体名和旧窗口类名，这里一并清掉
        HANDLE legacy = OpenMutexW(SYNCHRONIZE, FALSE, L"DeskBox_SingleInstance_v1");
        if (legacy) {
            CloseHandle(legacy);
            for (int i = 0; i < 30; ++i) {
                HWND old = FindWindowW(L"DeskBoxHostWnd", nullptr);
                if (!old) break;
                DWORD pid = 0;
                GetWindowThreadProcessId(old, &pid);
                PostMessageW(old, WM_CLOSE, 0, 0);
                Sleep(100);
                if (i == 12 && FindWindowW(L"DeskBoxHostWnd", nullptr) && pid) {
                    HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
                    if (hp) { TerminateProcess(hp, 0); CloseHandle(hp); }
                    Sleep(300);
                }
            }
            Sleep(200);
        }
    }
    {
        HANDLE probe = CreateMutexW(nullptr, FALSE, L"FeiZhuoDeskBox_SingleInstance_v1");
        bool running = (probe && GetLastError() == ERROR_ALREADY_EXISTS);
        if (probe) CloseHandle(probe);
        if (running) {
            Log(L"发现旧实例，让它退出后接管");
            for (int i = 0; i < 30; ++i) {
                HWND old = FindWindowW(HOST_CLASS, nullptr);
                if (!old) break;
                DWORD pid = 0;
                GetWindowThreadProcessId(old, &pid);
                PostMessageW(old, WM_CLOSE, 0, 0);
                Sleep(100);
                if (i == 12 && FindWindowW(HOST_CLASS, nullptr) && pid) {
                    HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
                    if (hp) { TerminateProcess(hp, 0); CloseHandle(hp); }
                    Sleep(300);
                }
            }
            Sleep(200);
        }
    }

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"FeiZhuoDeskBox_SingleInstance_v1");

    Log(L"界面缩放 %.2f（像素常量已按此放大）", kScale);

    // 万一有人（或自测脚本）把测试用的环境变量留在了系统里，日志里必须一眼看出来，
    // 否则会以为自己在用真实配置，实际上盒子/桌面都是临时目录
    {
        wchar_t tc[MAX_PATH] = {0}, td[MAX_PATH] = {0};
        if (GetEnvironmentVariableW(L"FEIZHUO_DESKBOX_CFG", tc, MAX_PATH) && tc[0])
            Log(L"⚠ 正在使用测试配置 %ls（自测专用，不适合日常使用）", tc);
        if (GetEnvironmentVariableW(L"FEIZHUO_DESKBOX_DESKTOP", td, MAX_PATH) && td[0])
            Log(L"⚠ 桌面目录被改写为 %ls（自测专用）", td);
    }

    Gdiplus::GdiplusStartupInput gsi;
    Gdiplus::GdiplusStartup(&g_gdiToken, &gsi, nullptr);

    // 系统 OLE 拖放（盒子的 DragEnter/Drop）需要 OLE 初始化
    HRESULT hrOle = OleInitialize(nullptr);
    if (FAILED(hrOle)) Log(L"OleInitialize 失败 hr=0x%08X", (unsigned)hrOle);

    WNDCLASSEXW wc = {0};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = HostProc;
    wc.hInstance     = hInst;
    wc.lpszClassName = HOST_CLASS;
    RegisterClassExW(&wc);

    HWND host = CreateWindowExW(0, HOST_CLASS, APP_TITLE, 0,
                                0, 0, 0, 0, nullptr, nullptr, hInst, nullptr);
    if (!host) return 0;

    App::Get().SetHost(host);
    App::Get().Init(hInst);
    g_showDialogs = true;      // 进了界面才允许弹提示框（命令行自测不能被弹窗卡住）

    g_input.Install(&App::Get());
    g_taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");
    AddTrayIcon(host);

    SetTimer(host, 1, 200, nullptr);
    SetTimer(host, 2, 60, nullptr);

    // v19：全局热键 Ctrl+Alt+B 显示/隐藏所有盒子（被别的程序占了就记日志，不影响启动）
    if (!RegisterHotKey(host, 0xB0B, MOD_CONTROL | MOD_ALT, 'B'))
        Log(L"全局热键 Ctrl+Alt+B 注册失败 err=%u", GetLastError());
    else
        Log(L"全局热键 Ctrl+Alt+B 已注册");

    // 随系统启动：默认开启；每次启动顺便把注册表里的路径修正为当前 exe 位置
    if (App::Get().Config().autostart) App::ApplyAutoStart(true);

    Log(L"==== " APP_NAME " 启动 ====");

    // 使用统计：界面起来之后报一次 start（后台线程，失败静默，不影响使用）
    updater::TrackAsync(nullptr);

    // 启动 6 秒后自动检查更新（后台线程，每天最多一次；有新版才弹「发现新版本」）
    updater::StartAutoCheck(host, 6000);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    KillTimer(host, 1);
    KillTimer(host, 2);
    g_input.Uninstall();
    RemoveTrayIcon();
    App::Get().Shutdown();
    if (g_icon) DestroyIcon(g_icon);
    GlassRelease();              // 毛玻璃底图要在 GDI+ 卸载前释放，否则退出会崩
    Gdiplus::GdiplusShutdown(g_gdiToken);
    if (mutex) CloseHandle(mutex);
    return 0;
}
