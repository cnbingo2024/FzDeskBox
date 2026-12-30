// updater.cpp —— 关于我们 + 在线更新（WinHTTP，无第三方依赖）
// 设计原则：
//   1) 检查更新失败绝不打扰正常使用，只把原因返回/写日志；
//   2) 更新包先下到临时目录、校验大小，再交给一个临时 .cmd 在本进程退出后替换 exe；
//   3) 公司名 / 官网 / 版本号都来自 updater.h 的常量，界面不写死。
#include "updater.h"
#include "config.h"
#include <winhttp.h>
#include <shlobj.h>
#include <wincrypt.h>
#include <cctype>
#include <thread>
#include <mutex>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "advapi32.lib")

namespace {

// ---------------------------------------------------------------- 小工具
std::wstring U8ToW(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

// 简易 JSON / key=value 取值：找到 key 之后跳过 : = " 空格，读到 " , 空白 } 为止
std::wstring PickValue(const std::wstring& body, const wchar_t* key) {
    size_t pos = body.find(key);
    if (pos == std::wstring::npos) return std::wstring();
    size_t i = pos + wcslen(key);
    while (i < body.size() && (body[i] == L'"' || body[i] == L':' || body[i] == L'=' ||
                               body[i] == L' ' || body[i] == L'\t')) ++i;
    size_t j = i;
    while (j < body.size() && body[j] != L'"' && body[j] != L',' && body[j] != L'}' &&
           body[j] != L'\r' && body[j] != L'\n') ++j;
    std::wstring v = body.substr(i, j - i);
    while (!v.empty() && (v.back() == L' ' || v.back() == L'\t')) v.pop_back();
    return v;
}

// ---------------------------------------------------------------- HTTP GET
bool HttpGet(const std::wstring& url, std::string& out, int timeoutMs, std::wstring& err) {
    out.clear();
    URL_COMPONENTS uc = {0};
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = (DWORD)-1;
    uc.dwHostNameLength = (DWORD)-1;
    uc.dwUrlPathLength = (DWORD)-1;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(url.c_str(), (DWORD)url.size(), 0, &uc)) {
        err = L"地址格式不对：" + url;
        return false;
    }
    std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength) path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    if (path.empty()) path = L"/";

    std::wstring ua = L"FeiZhuoDeskBox/" + std::wstring(kAppVersion);
    HINTERNET ses = WinHttpOpen(ua.c_str(),
                                WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) { err = L"WinHttpOpen 失败"; return false; }
    WinHttpSetTimeouts(ses, timeoutMs, timeoutMs, timeoutMs, timeoutMs);

    bool ok = false;
    HINTERNET con = WinHttpConnect(ses, host.c_str(), uc.nPort, 0);
    if (!con) {
        err = L"连不上服务器：" + host;
    } else {
        DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET req = WinHttpOpenRequest(con, L"GET", path.c_str(), nullptr,
                                           WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (!req) {
            err = L"WinHttpOpenRequest 失败";
        } else {
            // 有些服务器要求 UA 里不带太旧的东西；额外声明一下我们能收 UTF-8
            WinHttpAddRequestHeaders(req, L"Accept: */*\r\nCache-Control: no-cache\r\n",
                                     (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
            if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                    WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
                !WinHttpReceiveResponse(req, nullptr)) {
                err = L"请求失败（网络或服务器不可达）";
            } else {
                DWORD code = 0, len = sizeof(code);
                WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &code, &len, WINHTTP_NO_HEADER_INDEX);
                if (code != 200) {
                    err = L"服务器返回 HTTP " + std::to_wstring(code);
                    if (code == 404)
                        err += L"（更新清单还没放到服务器上，先上传 update.json 即可）";
                } else {
                    ok = true;
                    for (;;) {
                        DWORD avail = 0;
                        if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
                        std::string buf(avail, 0);
                        DWORD got = 0;
                        if (!WinHttpReadData(req, &buf[0], avail, &got) || got == 0) break;
                        buf.resize(got);
                        out += buf;
                        if (out.size() > 8u * 1024 * 1024) { err = L"响应过大，已中止"; ok = false; break; }
                    }
                }
            }
            WinHttpCloseHandle(req);
        }
        WinHttpCloseHandle(con);
    }
    WinHttpCloseHandle(ses);
    if (ok && out.empty()) { err = L"服务器返回空内容"; ok = false; }
    return ok;
}

// ---------------------------------------------------------------- HTTP POST（使用统计）
bool HttpPostForm(const std::wstring& url, const std::string& body, int timeoutMs) {
    URL_COMPONENTS uc = {0};
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = (DWORD)-1;
    uc.dwHostNameLength = (DWORD)-1;
    uc.dwUrlPathLength = (DWORD)-1;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(url.c_str(), (DWORD)url.size(), 0, &uc)) return false;
    std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength) path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    if (path.empty()) path = L"/";

    std::wstring ua = L"FeiZhuoDeskBox/" + std::wstring(kAppVersion);
    HINTERNET ses = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) return false;
    WinHttpSetTimeouts(ses, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
    bool ok = false;
    HINTERNET con = WinHttpConnect(ses, host.c_str(), uc.nPort, 0);
    if (con) {
        DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET req = WinHttpOpenRequest(con, L"POST", path.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (req) {
            WinHttpAddRequestHeaders(req,
                L"Content-Type: application/x-www-form-urlencoded\r\nAccept: application/json\r\n",
                (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
            ok = WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                    (LPVOID)body.data(), (DWORD)body.size(),
                                    (DWORD)body.size(), 0) &&
                 WinHttpReceiveResponse(req, nullptr);
            WinHttpCloseHandle(req);
        }
        WinHttpCloseHandle(con);
    }
    WinHttpCloseHandle(ses);
    return ok;
}

// ---------------------------------------------------------------- 设备号 / 统计上报
std::string Md5Hex(const std::string& in) {
    std::string hex;
    HCRYPTPROV prov = 0;
    HCRYPTHASH h = 0;
    if (!CryptAcquireContextW(&prov, nullptr, nullptr, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) return hex;
    if (CryptCreateHash(prov, CALG_MD5, 0, 0, &h)) {
        if (CryptHashData(h, (const BYTE*)in.data(), (DWORD)in.size(), 0)) {
            BYTE dig[16] = {0};
            DWORD len = sizeof(dig);
            if (CryptGetHashParam(h, HP_HASHVAL, dig, &len, 0)) {
                static const char* kHex = "0123456789abcdef";
                for (DWORD i = 0; i < len; ++i) {
                    hex.push_back(kHex[dig[i] >> 4]);
                    hex.push_back(kHex[dig[i] & 0xF]);
                }
            }
        }
        CryptDestroyHash(h);
    }
    CryptReleaseContext(prov, 0);
    return hex;
}

// 机器码：HKLM\SOFTWARE\Microsoft\Cryptography\MachineGuid 的 MD5（不可逆到人）
std::string MachineUid() {
    std::string raw;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", 0,
                      KEY_READ | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS) {
        wchar_t buf[256] = {0};
        DWORD cb = sizeof(buf) - sizeof(wchar_t);
        DWORD type = 0;
        if (RegQueryValueExW(key, L"MachineGuid", nullptr, &type, (LPBYTE)buf, &cb) == ERROR_SUCCESS) {
            int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
            if (n > 1) {
                std::string s((size_t)n - 1, 0);
                WideCharToMultiByte(CP_UTF8, 0, buf, -1, &s[0], n, nullptr, nullptr);
                raw = s;
            }
        }
        RegCloseKey(key);
    }
    if (raw.empty()) {
        wchar_t name[MAX_COMPUTERNAME_LENGTH + 1] = {0};
        DWORD n = MAX_COMPUTERNAME_LENGTH + 1;
        if (GetComputerNameW(name, &n)) {
            int m = WideCharToMultiByte(CP_UTF8, 0, name, -1, nullptr, 0, nullptr, nullptr);
            if (m > 1) raw.assign((size_t)m - 1, 0), WideCharToMultiByte(CP_UTF8, 0, name, -1, &raw[0], m, nullptr, nullptr);
        }
    }
    return Md5Hex(raw);
}

std::string UrlEncode(const std::string& s) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out.push_back((char)c);
        else { out.push_back('%'); out.push_back(kHex[c >> 4]); out.push_back(kHex[c & 0xF]); }
    }
    return out;
}

struct TrackJob { std::string event; };

// 拼上报体：key / event / ver / os / uid
std::string TrackBody(const std::string& event) {
    std::string ver;
    int n = WideCharToMultiByte(CP_UTF8, 0, kAppVersion, -1, nullptr, 0, nullptr, nullptr);
    if (n > 1) { ver.assign((size_t)n - 1, 0); WideCharToMultiByte(CP_UTF8, 0, kAppVersion, -1, &ver[0], n, nullptr, nullptr); }
    return "key=" + std::string(kTrackKey) +
           "&event=" + UrlEncode(event) +
           "&ver=" + UrlEncode(ver) +
           "&os=windows&uid=" + MachineUid();
}

DWORD WINAPI TrackThread(LPVOID param) {
    TrackJob* job = (TrackJob*)param;
    std::string body = TrackBody(job->event);
    HttpPostForm(kTrackUrl, body, 3000);   // 失败静默，不重试
    delete job;
    return 0;
}

}  // namespace

namespace updater {

bool TrackSync(const wchar_t* event) {
    std::string ev = "start";
    if (event && event[0]) {
        int n = WideCharToMultiByte(CP_UTF8, 0, event, -1, nullptr, 0, nullptr, nullptr);
        if (n > 1) { ev.assign((size_t)n - 1, 0); WideCharToMultiByte(CP_UTF8, 0, event, -1, &ev[0], n, nullptr, nullptr); }
    }
    return HttpPostForm(kTrackUrl, TrackBody(ev), 3000);
}

void TrackAsync(const wchar_t* event) {
    // 自测实例（指定测试配置 / 假桌面）一律不统计，免得污染线上数据
    wchar_t buf[MAX_PATH] = {0};
    if (GetEnvironmentVariableW(L"FEIZHUO_DESKBOX_CFG", buf, MAX_PATH) && buf[0]) return;
    if (GetEnvironmentVariableW(L"FEIZHUO_DESKBOX_DESKTOP", buf, MAX_PATH) && buf[0]) return;

    TrackJob* job = new TrackJob();
    job->event = "start";
    if (event && event[0]) {
        int n = WideCharToMultiByte(CP_UTF8, 0, event, -1, nullptr, 0, nullptr, nullptr);
        if (n > 1) {
            job->event.assign((size_t)n - 1, 0);
            WideCharToMultiByte(CP_UTF8, 0, event, -1, &job->event[0], n, nullptr, nullptr);
        }
    }
    HANDLE th = CreateThread(nullptr, 0, TrackThread, job, 0, nullptr);
    if (th) CloseHandle(th);
    else delete job;
}

std::wstring EffectiveUrl() {
    wchar_t env[MAX_PATH * 4] = {0};
    if (GetEnvironmentVariableW(L"FEIZHUO_DESKBOX_UPDATE_URL", env, MAX_PATH * 4) && env[0])
        return env;
    return kUpdateUrl;
}

int CompareVersion(const std::wstring& a, const std::wstring& b) {
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        long va = 0, vb = 0;
        while (i < a.size() && !iswdigit(a[i])) ++i;
        while (j < b.size() && !iswdigit(b[j])) ++j;
        while (i < a.size() && iswdigit(a[i])) va = va * 10 + (a[i++] - L'0');
        while (j < b.size() && iswdigit(b[j])) vb = vb * 10 + (b[j++] - L'0');
        if (va != vb) return va > vb ? 1 : -1;
        if (i >= a.size() && j >= b.size()) break;
    }
    return 0;
}

Info Check() {
    Info info;
    std::string raw;
    std::wstring err;
    if (!HttpGet(EffectiveUrl(), raw, 8000, err)) {
        info.error = err;
        Log(L"检查更新失败: %ls", err.c_str());
        return info;
    }
    std::wstring body = U8ToW(raw);
    info.version = PickValue(body, L"version");
    if (info.version.empty()) info.version = PickValue(body, L"ver");
    info.url   = PickValue(body, L"url");
    if (info.url.empty()) info.url = PickValue(body, L"download");
    info.notes = PickValue(body, L"notes");
    if (info.notes.empty()) info.notes = PickValue(body, L"changelog");
    if (info.version.empty()) {
        info.error = L"服务器返回内容里没有 version 字段";
        Log(L"检查更新失败: %ls", info.error.c_str());
        return info;
    }
    Log(L"检查更新: 服务器版本 %ls（本机 %ls）", info.version.c_str(), kAppVersion);
    return info;
}

bool Download(const std::wstring& url, std::wstring& savedPath, std::wstring& err) {
    return DownloadTo(url, L"", savedPath, err);
}

// outPath 为空时落到 %TEMP%\FeiZhuoDeskBox_update.exe
bool DownloadTo(const std::wstring& url, const std::wstring& outPath,
                std::wstring& savedPath, std::wstring& err) {
    std::string raw;
    if (!HttpGet(url, raw, 20000, err)) return false;
    if (raw.size() < 64 * 1024) {                    // 太小一定不是 exe
        err = L"下载到的文件太小（" + std::to_wstring(raw.size()) + L" 字节），可能不是安装包";
        return false;
    }
    if (raw.size() > 2 && raw[0] == 'M' && raw[1] == 'Z') {
        // 正常的 PE 头
    } else {
        err = L"下载到的不是可执行文件（缺少 MZ 头）";
        return false;
    }
    wchar_t tmpDir[MAX_PATH] = {0};
    GetTempPathW(MAX_PATH, tmpDir);
    std::wstring path = outPath.empty() ? (std::wstring(tmpDir) + L"FeiZhuoDeskBox_update.exe")
                                        : outPath;
    DeleteFileW(path.c_str());
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) { err = L"写文件失败: " + path; return false; }
    size_t wrote = fwrite(raw.data(), 1, raw.size(), f);
    fclose(f);
    if (wrote != raw.size()) { err = L"临时文件写入不完整"; return false; }
    savedPath = path;
    Log(L"已下载新版本: %ls（%zu 字节）", path.c_str(), raw.size());
    return true;
}

// 伴生进程：等 pid 退出后把 newExe 覆盖到 target，再启动 target。
// 用自己的一份副本做这件事，比 cmd 脚本可靠得多（不受代码页/引号/杀软启发式影响），
// 覆盖失败会重试，且绝不在失败时删掉更新包。
int WaitAndReplace(unsigned long pid, const std::wstring& newExe, const std::wstring& target) {
    if (pid) {
        HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
        if (h) {
            WaitForSingleObject(h, 60000);       // 最多等 60 秒
            CloseHandle(h);
        }
    }
    Sleep(400);                                   // 给外壳一点时间释放文件句柄

    bool done = false;
    DWORD last = 0;
    for (int i = 0; i < 30 && !done; ++i) {
        if (MoveFileExW(newExe.c_str(), target.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
            done = true;
            break;
        }
        last = GetLastError();
        Sleep(300);
    }
    if (!done) {
        Log(L"更新替换失败: %ls -> %ls err=%lu（更新包保留）", newExe.c_str(), target.c_str(), last);
        return 4;
    }
    Log(L"更新替换完成: %ls", target.c_str());
    SHELLEXECUTEINFOW ei = {0};
    ei.cbSize = sizeof(ei);
    ei.fMask  = SEE_MASK_FLAG_NO_UI;
    ei.lpVerb = L"open";
    ei.lpFile = target.c_str();
    ei.nShow  = SW_SHOWNORMAL;
    ShellExecuteExW(&ei);
    return 0;
}

bool ApplyAndRestart(const std::wstring& newExe, std::wstring& err) {
    wchar_t self[MAX_PATH] = {0};
    if (!GetModuleFileNameW(nullptr, self, MAX_PATH)) { err = L"取自身路径失败"; return false; }

    // 1) 把自己复制成临时目录里的"更新助手"
    wchar_t tmpDir[MAX_PATH] = {0};
    GetTempPathW(MAX_PATH, tmpDir);
    std::wstring helper = std::wstring(tmpDir) + L"FzDeskBox_updater.exe";
    DeleteFileW(helper.c_str());
    if (!CopyFileW(self, helper.c_str(), FALSE)) {
        err = L"准备更新助手失败（err=" + std::to_wstring(GetLastError()) + L"）";
        return false;
    }

    // 2) 用它启动：--replace-after <本进程PID> <新版本> <目标exe>
    std::wstring args = L"--replace-after " + std::to_wstring(GetCurrentProcessId()) +
                        L" \"" + newExe + L"\" \"" + std::wstring(self) + L"\"";
    SHELLEXECUTEINFOW ei = {0};
    ei.cbSize = sizeof(ei);
    ei.fMask  = SEE_MASK_FLAG_NO_UI;
    ei.lpVerb = L"open";
    ei.lpFile = helper.c_str();
    ei.lpParameters = args.c_str();
    ei.nShow  = SW_HIDE;
    if (!ShellExecuteExW(&ei)) { err = L"启动更新助手失败"; return false; }

    Log(L"在线更新: 已启动更新助手，等本进程退出后替换 %ls", self);
    return true;
}

// ---------------------------------------------------------------- 关于我们
namespace {

struct AboutCtx {
    HWND  hwnd = nullptr;
    HFONT bigFont = nullptr;
    HFONT midFont = nullptr;
    HFONT smlFont = nullptr;
    int   hotBtn = -1;          // 鼠标悬停的按钮
};

AboutCtx g_about;

void LinkToSite(HWND owner) {
    ShellExecuteW(owner, L"open", kAppWebsite, nullptr, nullptr, SW_SHOWNORMAL);
}

void LinkToFeedback(HWND owner) { OpenFeedback(owner); }

void PaintAbout(HDC dc, int cw, int ch) {
    RECT rc = {0, 0, cw, ch};
    // 背景：浅灰渐变（和关于窗口风格一致）
    HBRUSH bg = CreateSolidBrush(RGB(250, 250, 252));
    FillRect(dc, &rc, bg);
    DeleteObject(bg);

    SetBkMode(dc, TRANSPARENT);

    // 标题
    SelectObject(dc, g_about.bigFont);
    SetTextColor(dc, RGB(28, 32, 40));
    RECT r1 = {24, 20, rc.right - 24, 58};
    DrawTextW(dc, L"桌面盒子", -1, &r1, DT_LEFT | DT_SINGLELINE | DT_VCENTER);

    SelectObject(dc, g_about.midFont);
    SetTextColor(dc, RGB(110, 116, 128));
    RECT r2 = {24, 56, rc.right - 24, 82};
    DrawTextW(dc, L"FzDeskBox  ·  Windows 桌面整理工具", -1, &r2,
              DT_LEFT | DT_SINGLELINE | DT_VCENTER);

    // 分割线
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(226, 228, 234));
    HGDIOBJ oldPen = SelectObject(dc, pen);
    MoveToEx(dc, 24, 92, nullptr);
    LineTo(dc, rc.right - 24, 92);
    SelectObject(dc, oldPen);
    DeleteObject(pen);

    SelectObject(dc, g_about.smlFont);
    SetTextColor(dc, RGB(60, 66, 78));
    RECT r3 = {24, 104, rc.right - 24, 126};
    DrawTextW(dc, (std::wstring(L"开发者：") + kAppVendor).c_str(), -1, &r3,
              DT_LEFT | DT_SINGLELINE | DT_VCENTER);

    RECT r4 = {24, 128, rc.right - 24, 150};
    DrawTextW(dc, (std::wstring(L"当前版本：") + kAppVersion).c_str(), -1, &r4,
              DT_LEFT | DT_SINGLELINE | DT_VCENTER);

    RECT r5 = {24, 152, rc.right - 24, 174};
    DrawTextW(dc, (std::wstring(L"官方网站：") + kAppWebsite).c_str(), -1, &r5,
              DT_LEFT | DT_SINGLELINE | DT_VCENTER);

    SetTextColor(dc, RGB(140, 146, 158));
    RECT r6 = {24, 182, rc.right - 24, 204};
    DrawTextW(dc, L"把桌面图标收进盒子，随时一键放回桌面。", -1, &r6,
              DT_LEFT | DT_SINGLELINE | DT_VCENTER);

    RECT r7 = {24, 204, rc.right - 24, 226};
    DrawTextW(dc, L"退出程序时，盒内文件全部回到桌面，不会丢。", -1, &r7,
              DT_LEFT | DT_SINGLELINE | DT_VCENTER);
}

// 关于窗口用的三套字体（首次使用时创建）
void InitAboutFonts() {
    if (g_about.bigFont) return;
    g_about.bigFont = CreateFontW(-26, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
                                  0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
    g_about.midFont = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                                  0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
    g_about.smlFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                                  0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
}

LRESULT CALLBACK AboutProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_about.hwnd = h;
        InitAboutFonts();
        struct { int id; const wchar_t* text; } btns[] = {
            { 1001, L"访问官网" }, { 1004, L"软件反馈" }, { 1002, L"检查更新" }, { 1003, L"关闭" }
        };
        int x = 24;
        for (auto& b : btns) {
            HWND btn = CreateWindowExW(0, L"BUTTON", b.text,
                                       WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                       x, 244, 100, 30, h, (HMENU)(INT_PTR)b.id,
                                       (HINSTANCE)GetWindowLongPtrW(h, GWLP_HINSTANCE), nullptr);
            SendMessageW(btn, WM_SETFONT, (WPARAM)g_about.smlFont, TRUE);
            x += 108;
        }
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT cr; GetClientRect(h, &cr);
        PaintAbout(dc, (int)cr.right, (int)cr.bottom);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case 1001: LinkToSite(h); return 0;
        case 1004: LinkToFeedback(h); return 0;
        case 1002: updater::CheckAndOffer(h, false); return 0;
        case 1003: DestroyWindow(h); return 0;
        case IDCANCEL: DestroyWindow(h); return 0;
        }
        return 0;
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        if (g_about.bigFont) DeleteObject(g_about.bigFont);
        if (g_about.midFont) DeleteObject(g_about.midFont);
        if (g_about.smlFont) DeleteObject(g_about.smlFont);
        g_about.bigFont = g_about.midFont = g_about.smlFont = nullptr;
        g_about.hwnd = nullptr;
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

// 「软件反馈」地址：带产品 slug / 来源 / 版本，站点打开后会自动选中本产品
std::wstring FeedbackUrl() {
    return std::wstring(kFeedbackUrl) + L"?product=" + kAppSlug +
           L"&from=app&ver=" + kAppVersion + L"&os=windows";
}

void OpenFeedback(HWND owner) {
    std::wstring url = FeedbackUrl();
    ShellExecuteW(owner, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// 把"关于我们"画成 PNG（自测/文档用，不开窗口、不占屏幕）
bool RenderAboutPng(const wchar_t* path) {
    Gdiplus::GdiplusStartupInput gsi;
    ULONG_PTR tok = 0;
    if (Gdiplus::GdiplusStartup(&tok, &gsi, nullptr) != Gdiplus::Ok) return false;
    bool ok = false;
    {
        InitAboutFonts();
        int w = 520, h = 276;
        Gdiplus::Bitmap bmp(w, h, PixelFormat32bppARGB);
        {
            Gdiplus::Graphics g(&bmp);
            HDC dc = g.GetHDC();
            PaintAbout(dc, w, h);
            g.ReleaseHDC(dc);
        }
        CLSID clsid;
        UINT num = 0, size = 0;
        if (Gdiplus::GetImageEncodersSize(&num, &size) == Gdiplus::Ok && size) {
            std::vector<BYTE> buf(size);
            auto* info = (Gdiplus::ImageCodecInfo*)buf.data();
            if (Gdiplus::GetImageEncoders(num, size, info) == Gdiplus::Ok) {
                for (UINT i = 0; i < num; ++i)
                    if (wcscmp(info[i].MimeType, L"image/png") == 0) { clsid = info[i].Clsid; ok = true; break; }
                if (ok) ok = bmp.Save(path, &clsid, nullptr) == Gdiplus::Ok;
            }
        }
    }
    Gdiplus::GdiplusShutdown(tok);
    return ok;
}

// 把"关于我们"窗口真实截一张（含按钮），自测/文档用
bool CaptureAboutPng(const wchar_t* path) {
    static bool inited = false;
    if (!inited) {
        WNDCLASSEXW wc = {0};
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = AboutProc;
        wc.hInstance     = GetModuleHandleW(nullptr);
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"FzAboutWnd";
        RegisterClassExW(&wc);
        inited = true;
    }
    int w = S(520), h = S(300);
    HWND dlg = CreateWindowExW(WS_EX_TOOLWINDOW, L"FzAboutWnd", L"关于我们",
                               WS_POPUP | WS_CAPTION, -4000, -4000, w, h,
                               nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!dlg) return false;
    ShowWindow(dlg, SW_SHOWNOACTIVATE);
    UpdateWindow(dlg);
    RECT rc;
    GetWindowRect(dlg, &rc);
    int cw = rc.right - rc.left, ch = rc.bottom - rc.top;

    bool ok = false;
    Gdiplus::GdiplusStartupInput gsi;
    ULONG_PTR tok = 0;
    if (Gdiplus::GdiplusStartup(&tok, &gsi, nullptr) == Gdiplus::Ok) {
        {
            Gdiplus::Bitmap bmp(cw, ch, PixelFormat32bppARGB);
            {
                Gdiplus::Graphics g(&bmp);
                HDC mem = g.GetHDC();
                // PrintWindow 需要整窗（含标题栏）
                BOOL got = PrintWindow(dlg, mem, 0);
                g.ReleaseHDC(mem);
                if (got) {
                    CLSID clsid;
                    UINT num = 0, size = 0;
                    Gdiplus::GetImageEncodersSize(&num, &size);
                    if (size) {
                        std::vector<BYTE> buf(size);
                        auto* info = (Gdiplus::ImageCodecInfo*)buf.data();
                        Gdiplus::GetImageEncoders(num, size, info);
                        for (UINT i = 0; i < num; ++i)
                            if (wcscmp(info[i].MimeType, L"image/png") == 0) { clsid = info[i].Clsid; break; }
                        ok = bmp.Save(path, &clsid, nullptr) == Gdiplus::Ok;
                    }
                }
            }
        }
        Gdiplus::GdiplusShutdown(tok);
    }
    DestroyWindow(dlg);
    return ok;
}

void ShowAbout(HWND owner) {
    static bool inited = false;
    if (!inited) {
        WNDCLASSEXW wc = {0};
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = AboutProc;
        wc.hInstance     = GetModuleHandleW(nullptr);
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"FzAboutWnd";
        RegisterClassExW(&wc);
        inited = true;
    }

    // 永远摆在屏幕正中心（所在显示器的工作区，扣掉任务栏），不看 owner 位置
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    const DWORD exstyle = WS_EX_DLGMODALFRAME | WS_EX_TOPMOST;
    int cw = S(520), ch = S(300);
    RECT fr = {0, 0, cw, ch};
    AdjustWindowRectEx(&fr, style, FALSE, exstyle);       // 加上标题栏与边框，得到外框尺寸
    int ow = fr.right - fr.left, oh = fr.bottom - fr.top;

    HMONITOR mon = owner ? MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST)
                         : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {0};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
        mi.rcWork.left = 0; mi.rcWork.top = 0;
        mi.rcWork.right = GetSystemMetrics(SM_CXSCREEN);
        mi.rcWork.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    int x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - ow) / 2;
    int y = mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - oh) / 2;

    HWND dlg = CreateWindowExW(exstyle, L"FzAboutWnd", L"关于我们", style,
                               x, y, ow, oh, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!dlg) return;
    // 有些外壳会改写初始位置，落位后再精确摆一次
    SetWindowPos(dlg, HWND_TOPMOST, x, y, ow, oh, SWP_SHOWWINDOW);
    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    UpdateWindow(dlg);

    MSG m;
    while (IsWindow(dlg) && GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dlg, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    if (owner) { EnableWindow(owner, TRUE); SetForegroundWindow(owner); }
}

static void OfferNewVersion(HWND owner, const Info& info);

void CheckAndOffer(HWND owner, bool silent) {
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    Info info = Check();
    SetCursor(old);

    if (!info.error.empty()) {
        if (!silent) {
            std::wstring msg = L"检查更新失败：\n\n" + info.error +
                               L"\n\n检查地址：\n" + EffectiveUrl() +
                               L"\n\n可以稍后再试，或访问官网手动下载：" + kAppWebsite;
            MessageBoxW(owner, msg.c_str(), L"在线更新", MB_ICONWARNING | MB_OK | MB_TOPMOST | MB_SETFOREGROUND);
        }
        return;
    }

    int cmp = CompareVersion(info.version, kAppVersion);
    if (cmp <= 0) {
        if (!silent) {
            std::wstring msg = std::wstring(L"当前已是最新版本。\n\n本机版本：") + kAppVersion +
                               L"\n线上版本：" + info.version +
                               L"\n\n官网：" + kAppWebsite;
            MessageBoxW(owner, msg.c_str(), L"在线更新", MB_ICONINFORMATION | MB_OK | MB_TOPMOST | MB_SETFOREGROUND);
        }
        return;
    }

    OfferNewVersion(owner, info);
}

// ---------------------------------------------------------------- 启动时自动检查更新
namespace {

std::mutex g_autoMx;
updater::Info g_pendingInfo;
bool g_hasPending = false;

std::wstring LastCheckPath() {
    std::wstring dir = ConfigDir();
    if (dir.empty()) return std::wstring();
    return dir + L"\\last_update_check.txt";
}

std::wstring TodayStamp() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t buf[32] = {0};
    swprintf(buf, 32, L"%04d-%02d-%02d", st.wYear, st.wMonth, st.wDay);
    return buf;
}

}  // namespace

bool AutoCheckedToday() {
    std::wstring p = LastCheckPath();
    if (p.empty()) return false;
    FILE* f = _wfopen(p.c_str(), L"rt, ccs=UTF-8");
    if (!f) return false;
    wchar_t buf[64] = {0};
    bool same = false;
    if (fgetws(buf, 64, f)) {
        std::wstring s(buf);
        while (!s.empty() && (s.back() == L'\r' || s.back() == L'\n' || s.back() == L' ')) s.pop_back();
        same = (s == TodayStamp());
    }
    fclose(f);
    return same;
}

static void MarkCheckedToday() {
    std::wstring p = LastCheckPath();
    if (p.empty()) return;
    FILE* f = _wfopen(p.c_str(), L"wt, ccs=UTF-8");
    if (!f) return;
    std::wstring s = TodayStamp();
    fputws(s.c_str(), f);
    fclose(f);
}

void StartAutoCheck(HWND host, int delayMs) {
    // 自测实例（换过配置目录/桌面目录）不联网检查，避免干扰脚本与真实统计；
    // 要测「启动自动检查」这条链路可设 FEIZHUO_DESKBOX_ALLOW_AUTOCHECK=1 放行
    wchar_t ov[MAX_PATH] = {0};
    wchar_t allow[MAX_PATH] = {0};
    bool allowTest = GetEnvironmentVariableW(L"FEIZHUO_DESKBOX_ALLOW_AUTOCHECK", allow, MAX_PATH) &&
                     allow[0] && wcscmp(allow, L"0") != 0;
    if (!allowTest && GetEnvironmentVariableW(L"FEIZHUO_DESKBOX_CFG", ov, MAX_PATH) && ov[0]) {
        Log(L"自动检查更新：测试配置下已跳过");
        return;
    }
    std::thread([host, delayMs]() {
        Sleep((DWORD)(delayMs < 0 ? 0 : delayMs));
        if (AutoCheckedToday()) {
            Log(L"自动检查更新：今天已查过，跳过");
            return;
        }
        updater::Info info = updater::Check();
        MarkCheckedToday();
        if (!info.error.empty()) {
            Log(L"自动检查更新失败（静默）：%ls", info.error.c_str());
            return;
        }
        int cmp = updater::CompareVersion(info.version, kAppVersion);
        if (cmp <= 0) {
            Log(L"自动检查更新：已是最新（本机 %ls / 线上 %ls）", kAppVersion, info.version.c_str());
            return;
        }
        Log(L"自动检查更新：发现新版本 %ls，等待用户确认", info.version.c_str());
        {
            std::lock_guard<std::mutex> lk(g_autoMx);
            g_pendingInfo = info;
            g_hasPending = true;
        }
        if (host && IsWindow(host)) PostMessageW(host, WM_DESKBOX_UPDATE_READY, 0, 0);
    }).detach();
}

void OfferPendingUpdate(HWND owner) {
    updater::Info info;
    {
        std::lock_guard<std::mutex> lk(g_autoMx);
        if (!g_hasPending) return;
        info = g_pendingInfo;
        g_hasPending = false;
        g_pendingInfo = updater::Info();
    }
    OfferNewVersion(owner, info);
}

// 「发现新版本 N」确认框 + 下载 + 自我替换（手动检查与启动自动检查共用）
static void OfferNewVersion(HWND owner, const Info& info) {
    HCURSOR old = nullptr;
    std::wstring msg = L"发现新版本 " + info.version + L"（本机 " + kAppVersion + L"）。";
    if (!info.notes.empty()) msg += L"\n\n更新内容：" + info.notes;
    msg += L"\n\n现在下载并自动更新吗？更新时程序会自动重启。";
    if (MessageBoxW(owner, msg.c_str(), L"发现新版本",
                    MB_ICONQUESTION | MB_YESNO | MB_TOPMOST | MB_SETFOREGROUND) != IDYES)
        return;

    if (info.url.empty()) {
        MessageBoxW(owner,
                    (L"这次更新没有提供直接下载地址，请到官网下载最新版本：\n" +
                     std::wstring(kAppWebsite)).c_str(),
                    L"在线更新", MB_ICONINFORMATION | MB_OK | MB_TOPMOST | MB_SETFOREGROUND);
        LinkToSite(owner);
        return;
    }

    std::wstring saved, err;
    old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    bool ok = Download(info.url, saved, err);
    SetCursor(old);
    if (!ok) {
        MessageBoxW(owner, (L"下载失败：" + err + L"\n\n请到官网手动下载：" + kAppWebsite).c_str(),
                    L"在线更新", MB_ICONERROR | MB_OK | MB_TOPMOST | MB_SETFOREGROUND);
        return;
    }
    if (!ApplyAndRestart(saved, err)) {
        MessageBoxW(owner, (L"启动更新失败：" + err).c_str(), L"在线更新", MB_ICONERROR | MB_OK | MB_TOPMOST | MB_SETFOREGROUND);
        return;
    }
    MessageBoxW(owner, L"更新包已下载，程序将退出并自动替换为新版本。", L"在线更新",
                MB_ICONINFORMATION | MB_OK | MB_TOPMOST | MB_SETFOREGROUND);
    HWND host = GetParent(owner);
    if (owner) PostMessageW(owner, WM_CLOSE, 0, 0);
    if (host) PostMessageW(host, WM_CLOSE, 0, 0);
}

}  // namespace updater
