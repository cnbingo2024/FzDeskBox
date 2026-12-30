// updater.h —— 关于我们 + 在线更新
// 版本号、官网、更新地址都集中在 kApp* 常量里，改一处全局生效。
#pragma once
#include "common.h"

inline const wchar_t* kAppTitle    = L"桌面盒子（FzDeskBox）";
inline const wchar_t* kAppVendor   = L"飞卓软件 FzDesker";
inline const wchar_t* kAppVersion  = L"23.2.4";                          // 当前版本，在线更新拿它比大小
inline const wchar_t* kAppWebsite  = L"https://www.80pm.com";
inline const wchar_t* kAppSlug     = L"fzdeskbox";                        // 工具站产品 slug（反馈、下载页）
inline const wchar_t* kUpdateUrl   = L"https://tools.80pm.com/fzdeskbox/version.json";
inline const wchar_t* kFeedbackUrl = L"https://tools.80pm.com/feedback.php";   // 「软件反馈」入口
// 使用统计（工具站 /api/track.php，密钥与产品记录 id=8 对应）
inline const wchar_t* kTrackUrl    = L"https://tools.80pm.com/api/track.php";
inline const char*    kTrackKey    = "fz_7c5c346efc0a6e32f3f7f82475b49d13";

namespace updater {

// 检查结果
struct Info {
    std::wstring version;     // 服务器上的最新版本
    std::wstring url;         // 新版本 exe 下载地址（可为空：只提示不发下载）
    std::wstring notes;       // 更新说明
    std::wstring error;       // 非空 = 这次检查失败的原因
};

// 实际使用的检查地址（配置 updateurl= / 环境变量 FEIZHUO_DESKBOX_UPDATE_URL 可覆盖）
std::wstring EffectiveUrl();
// 联网检查（同步，最多约 10 秒）。不会弹窗，失败只把原因写进 Info::error
Info Check();
// 版本比较：a>b 返回 1，相等 0，a<b 返回 -1（按点分段，纯数字段按数值比）
int CompareVersion(const std::wstring& a, const std::wstring& b);

// 下载新版本到临时目录（成功返回 true 并写 savedPath）
bool Download(const std::wstring& url, std::wstring& savedPath, std::wstring& err);
// 同上，但可以指定落盘路径（outPath 为空则用临时目录）
bool DownloadTo(const std::wstring& url, const std::wstring& outPath,
                std::wstring& savedPath, std::wstring& err);
// 关掉自己、替换 exe、重新启动（通过一个临时 .cmd 完成）
bool ApplyAndRestart(const std::wstring& newExe, std::wstring& err);
// 更新助手：等 pid 退出后把 newExe 覆盖到 target 并重启（内部用，也可手动调用自测）
int  WaitAndReplace(unsigned long pid, const std::wstring& newExe, const std::wstring& target);

// 关于我们窗口（官网 / 软件反馈 / 版本 / 检查更新按钮）
void ShowAbout(HWND owner);
// 「软件反馈」地址：tools.80pm.com/feedback.php?product=<slug>&from=app&ver=<版本>&os=windows
std::wstring FeedbackUrl();
// 用默认浏览器打开反馈页（关于面板的「软件反馈」按钮走这里）
void OpenFeedback(HWND owner);
// 把关于窗口画成 PNG（自测用）
bool RenderAboutPng(const wchar_t* path);
// 真实截一张关于窗口（含按钮），自测用
bool CaptureAboutPng(const wchar_t* path);
// 手动或自动检查更新；silent=true 时"已是最新"不打扰用户
void CheckAndOffer(HWND owner, bool silent);

// 启动时自动检查：后台线程等 delayMs 后联网查一次，有新版就 PostMessage(host, WM_DESKBOX_UPDATE_READY)，
// 由宿主窗口调用 OfferPendingUpdate() 弹「发现新版本」确认框。
// 细节：每天最多自动查一次（%APPDATA%\FeiZhuoDeskBox\last_update_check.txt 记日期），
//       网络失败/已是最新都静默只写日志，绝不打扰用户。
void StartAutoCheck(HWND host, int delayMs);
// 宿主窗口收到 WM_DESKBOX_UPDATE_READY 后调用：把后台查到的结果弹成确认框
void OfferPendingUpdate(HWND owner);
// 今天是否已经自动查过（自测与日志用）
bool AutoCheckedToday();

// 使用统计：后台线程上报一次事件（失败静默，3 秒超时，不重试）
// event 传 nullptr/空 = "start"；功能点传 "feature_xxx"；升级成功传 "update"
void TrackAsync(const wchar_t* event);

// 同步上报一次（仅自测用，比如 --track-test），返回 HTTP 是否成功
bool TrackSync(const wchar_t* event);

}  // namespace updater
