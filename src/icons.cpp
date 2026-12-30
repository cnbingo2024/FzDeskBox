// icons.cpp —— 按路径取图标位图 / 显示名，并提供“桌面显示名 -> 路径”的映射
#include "icons.h"
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <commoncontrols.h>

// MinGW 的 uuid 库没有导出 IID_IImageList，这里自己声明（系统里同一个 GUID）
static const GUID kIIDIImageList =
    {0x46EB5926, 0x582E, 0x4017, {0x9F, 0xDF, 0xE8, 0x99, 0x8D, 0xAA, 0x09, 0x50}};

static bool IsVirtualPath(const std::wstring& p) {
    return p.size() > 2 && p[0] == L':' && p[1] == L':';
}

IconCache::~IconCache() {
    Clear();
}

void IconCache::Clear() {
    for (auto& p : bmp_) if (p.second) delete p.second;
    bmp_.clear();
    disp_.clear();
}

void IconCache::Invalidate() {
    built_ = false;
    deskMap_.clear();
    Clear();
}

void IconCache::TakeCache(const std::wstring& from, const std::wstring& to) {
    if (from == to || from.empty() || to.empty()) return;
    auto ib = bmp_.find(from);
    if (ib != bmp_.end()) {
        if (ib->second) bmp_[to] = ib->second;
        bmp_.erase(ib);          // 所有权转移，避免析构时重复 delete
    }
    auto id = disp_.find(from);
    if (id != disp_.end()) {
        disp_[to] = id->second;
        disp_.erase(id);
    }
}

void IconCache::BuildDesktopMap() {
    built_ = true;
    deskMap_.clear();

    IShellFolder* desk = nullptr;
    if (FAILED(SHGetDesktopFolder(&desk)) || !desk) return;

    IEnumIDList* e = nullptr;
    HRESULT hr = desk->EnumObjects(nullptr,
                                   SHCONTF_FOLDERS | SHCONTF_NONFOLDERS | SHCONTF_INCLUDEHIDDEN,
                                   &e);
    if (FAILED(hr) || !e) { desk->Release(); return; }

    LPITEMIDLIST pidl = nullptr;
    while (e->Next(1, &pidl, nullptr) == S_OK) {
        wchar_t nm[512]   = {0};
        wchar_t pth[1024] = {0};
        STRRET sr;

        if (SUCCEEDED(desk->GetDisplayNameOf(pidl, SHGDN_NORMAL, &sr)))
            StrRetToBufW(&sr, pidl, nm, 512);
        if (SUCCEEDED(desk->GetDisplayNameOf(pidl, SHGDN_FORPARSING, &sr)))
            StrRetToBufW(&sr, pidl, pth, 1024);
        if (nm[0] && pth[0]) deskMap_[nm] = pth;

        CoTaskMemFree(pidl);
    }
    e->Release();
    desk->Release();
    Log(L"IconCache: 桌面显示名映射 %d 项", (int)deskMap_.size());
}

std::wstring IconCache::PathOfDesktopName(const std::wstring& displayName) {
    if (!built_) BuildDesktopMap();
    auto it = deskMap_.find(displayName);
    return (it != deskMap_.end()) ? it->second : std::wstring();
}

const std::wstring& IconCache::DisplayName(const std::wstring& path) {
    auto it = disp_.find(path);
    if (it != disp_.end()) return it->second;

    std::wstring nm;
    SHFILEINFOW sfi;
    ZeroMemory(&sfi, sizeof(sfi));

    if (IsVirtualPath(path)) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr)) && pidl) {
            if (SHGetFileInfoW((LPCWSTR)pidl, 0, &sfi, sizeof(sfi), SHGFI_PIDL | SHGFI_DISPLAYNAME))
                nm = sfi.szDisplayName;
            CoTaskMemFree(pidl);
        }
    } else {
        if (SHGetFileInfoW(path.c_str(), 0, &sfi, sizeof(sfi), SHGFI_DISPLAYNAME) && sfi.szDisplayName[0])
            nm = sfi.szDisplayName;
        if (nm.empty()) {
            const wchar_t* f = PathFindFileNameW(path.c_str());
            nm = f ? f : path;
            size_t dot = nm.find_last_of(L'.');
            if (dot != std::wstring::npos && dot > 0) nm = nm.substr(0, dot);
        }
    }
    if (nm.empty()) nm = path;
    return disp_.emplace(path, nm).first->second;
}

// HICON -> 32bpp 预乘位图。
// 不能用 Gdiplus::Bitmap::FromHICON：它按 1 位蒙版处理，边缘变成硬锯齿，
// 商店应用那类图标还会整块变黑。这里自己读颜色位图 + 蒙版，保留原始 alpha。
static Gdiplus::Bitmap* BitmapFromHICON32(HICON h) {
    if (!h) return nullptr;
    ICONINFO ii;
    ZeroMemory(&ii, sizeof(ii));
    if (!GetIconInfo(h, &ii)) return nullptr;

    Gdiplus::Bitmap* out = nullptr;
    BITMAP bm;
    ZeroMemory(&bm, sizeof(bm));
    if (ii.hbmColor && GetObjectW(ii.hbmColor, sizeof(bm), &bm) &&
        bm.bmWidth > 0 && bm.bmHeight > 0) {

        const int w  = bm.bmWidth;
        const int hh = bm.bmHeight;
        const bool src32 = (bm.bmBitsPixel == 32);
        const int stride = w * 4;

        BITMAPINFO bi;
        ZeroMemory(&bi, sizeof(bi));
        bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth       = w;
        bi.bmiHeader.biHeight      = -hh;
        bi.bmiHeader.biPlanes      = 1;
        bi.bmiHeader.biBitCount    = 32;
        bi.bmiHeader.biCompression = BI_RGB;

        std::vector<BYTE> px((size_t)stride * hh, 0);
        HDC dc = GetDC(nullptr);
        int lines = GetDIBits(dc, ii.hbmColor, 0, (UINT)hh, px.data(), &bi, DIB_RGB_COLORS);

        // 1 位蒙版：1 = 透明
        std::vector<BYTE> mk;
        int mstride = ((w + 31) / 32) * 4;
        if (ii.hbmMask) {
            BITMAPINFO mib;
            ZeroMemory(&mib, sizeof(mib));
            mib.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
            mib.bmiHeader.biWidth       = w;
            mib.bmiHeader.biHeight      = -hh;
            mib.bmiHeader.biPlanes      = 1;
            mib.bmiHeader.biBitCount    = 1;
            mib.bmiHeader.biCompression = BI_RGB;
            mk.assign((size_t)mstride * hh, 0);
            if (GetDIBits(dc, ii.hbmMask, 0, (UINT)hh, mk.data(), &mib, DIB_RGB_COLORS) == 0)
                mk.clear();
        }
        ReleaseDC(nullptr, dc);

        if (lines > 0) {
            bool hasAlpha = false;
            if (src32) {
                for (int i = 3; i < (int)px.size(); i += 4) if (px[i]) { hasAlpha = true; break; }
            }
            // 32bpp 且真有 alpha：直接用（边缘本来就是系统抗锯齿好的）；否则只能靠蒙版
            bool premul = true;
            if (hasAlpha) {
                for (int y = 0; y < hh && premul; ++y) {
                    const BYTE* p = px.data() + (size_t)y * stride;
                    for (int x = 0; x < w; ++x, p += 4) {
                        BYTE a = p[3];
                        if (a > 0 && a < 255 && (p[0] > a || p[1] > a || p[2] > a)) { premul = false; break; }
                    }
                }
            }

            out = new Gdiplus::Bitmap(w, hh, PixelFormat32bppPARGB);
            Gdiplus::Rect rc(0, 0, w, hh);
            Gdiplus::BitmapData bd;
            if (out->LockBits(&rc, Gdiplus::ImageLockModeWrite, PixelFormat32bppPARGB, &bd) != Gdiplus::Ok) {
                delete out;
                out = nullptr;
            } else {
                for (int y = 0; y < hh; ++y) {
                    const BYTE* s = px.data() + (size_t)y * stride;
                    BYTE* d = (BYTE*)bd.Scan0 + (size_t)y * bd.Stride;
                    for (int x = 0; x < w; ++x, s += 4, d += 4) {
                        BYTE r = s[2], g2 = s[1], b = s[0];
                        BYTE a;
                        if (hasAlpha) {
                            a = s[3];
                            if (!premul) {
                                if (a != 255) { r = (BYTE)(r * a / 255); g2 = (BYTE)(g2 * a / 255); b = (BYTE)(b * a / 255); }
                            }
                        } else if (!mk.empty()) {
                            a = (mk[(size_t)y * mstride + (x >> 3)] & (0x80 >> (x & 7))) ? 0 : 255;
                        } else {
                            a = 255;
                        }
                        d[0] = b; d[1] = g2; d[2] = r; d[3] = a;
                    }
                }
                out->UnlockBits(&bd);
            }
        }
    }
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask)  DeleteObject(ii.hbmMask);
    return out;
}

// 从系统图标列表取 48x48 HICON 再转位图：这就是桌面正在画的那一张，alpha 由系统处理好
static Gdiplus::Bitmap* IconFromImageList(int iIcon) {
    if (iIcon < 0) return nullptr;
    IImageList* il = nullptr;
    // 高 DPI / 大图标档位：要 48px 以上的源图，否则放大后必然糊。
    // SHIL_JUMBO 是 256px，画的时候缩小，比 48px 拉大好得多。
    int listKind = (kIconSize > 48) ? SHIL_JUMBO : SHIL_EXTRALARGE;
    if (FAILED(SHGetImageList(listKind, kIIDIImageList, (void**)&il)) || !il) {
        il = nullptr;
        if (FAILED(SHGetImageList(SHIL_EXTRALARGE, kIIDIImageList, (void**)&il)) || !il)
            return nullptr;
    }
    Gdiplus::Bitmap* bmp = nullptr;
    HICON h = nullptr;
    if (SUCCEEDED(il->GetIcon(iIcon, ILD_TRANSPARENT, &h)) && h) {
        bmp = BitmapFromHICON32(h);
        DestroyIcon(h);
    }
    il->Release();
    return bmp;
}

// "通用文件"图标的索引：快捷方式解析不出图标时，shell 就给这张白纸
static int GenericFileIconIndex() {
    static int idx = -2;
    if (idx != -2) return idx;
    SHFILEINFOW sfi;
    ZeroMemory(&sfi, sizeof(sfi));
    idx = SHGetFileInfoW(L"__dbx_probe__.zzz", FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                         SHGFI_USEFILEATTRIBUTES | SHGFI_SYSICONINDEX) ? (int)sfi.iIcon : -1;
    return idx;
}

// HBITMAP(32bpp, 预乘 alpha) -> Gdiplus::Bitmap，必须走 GetDIBits 手动拷 ARGB。
// 直接 Bitmap::FromHBITMAP 会丢掉蒙版，透明区域变成黑块。
static Gdiplus::Bitmap* BitmapFromHBITMAP32(HBITMAP hb) {
    BITMAP bm;
    if (!GetObjectW(hb, sizeof(bm), &bm)) return nullptr;
    if (bm.bmBitsPixel != 32 || bm.bmWidth <= 0 || bm.bmHeight <= 0)
        return Gdiplus::Bitmap::FromHBITMAP(hb, nullptr);

    BITMAPINFO bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = bm.bmWidth;
    bi.bmiHeader.biHeight      = -bm.bmHeight;      // top-down
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    const int stride = bm.bmWidth * 4;
    std::vector<BYTE> buf((size_t)stride * (size_t)bm.bmHeight, 0);
    HDC dc = GetDC(nullptr);
    int lines = GetDIBits(dc, hb, 0, (UINT)bm.bmHeight, buf.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (lines == 0) return nullptr;

    // 判断 alpha 是不是预乘的：预乘数据里 RGB 不会超过 A。
    // 直通 ARGB 却按预乘解释，半透明边缘会发白 —— 就是那种“白色锯齿边”。
    bool premul = true;
    for (int y = 0; y < bm.bmHeight && premul; ++y) {
        const BYTE* p = buf.data() + (size_t)y * stride;
        for (int x = 0; x < bm.bmWidth; ++x, p += 4) {
            BYTE a = p[3];
            if (a > 0 && a < 255 && (p[0] > a || p[1] > a || p[2] > a)) { premul = false; break; }
        }
    }
    if (!premul) {
        for (int y = 0; y < bm.bmHeight; ++y) {
            BYTE* p = buf.data() + (size_t)y * stride;
            for (int x = 0; x < bm.bmWidth; ++x, p += 4) {
                BYTE a = p[3];
                if (a == 255) continue;
                p[0] = (BYTE)(p[0] * a / 255);
                p[1] = (BYTE)(p[1] * a / 255);
                p[2] = (BYTE)(p[2] * a / 255);
            }
        }
    }

    Gdiplus::Bitmap* out = new Gdiplus::Bitmap(bm.bmWidth, bm.bmHeight, PixelFormat32bppPARGB);
    Gdiplus::Rect rc(0, 0, bm.bmWidth, bm.bmHeight);
    Gdiplus::BitmapData bd;
    if (out->LockBits(&rc, Gdiplus::ImageLockModeWrite, PixelFormat32bppPARGB, &bd) != Gdiplus::Ok) {
        delete out;
        return nullptr;
    }
    for (int y = 0; y < bm.bmHeight; ++y)
        memcpy((BYTE*)bd.Scan0 + (size_t)y * bd.Stride,
               buf.data() + (size_t)y * stride, (size_t)stride);
    out->UnlockBits(&bd);
    return out;
}

// IShellItemImageFactory：和资源管理器桌面用的是同一套解析，
// 商店应用(.msix 快捷方式)、目标已移动的 .lnk 也能拿到真正的图标；
// 老的 SHGetFileInfo 对这类文件会退化成一张白纸。
static const GUID kFactoryIID =
    { 0xBCC18B79, 0xBA16, 0x442F, { 0x80, 0xC4, 0x8A, 0x59, 0xC3, 0x0C, 0x46, 0x3B } };

static Gdiplus::Bitmap* ImageFromShellItem(IShellItem* item) {
    if (!item) return nullptr;
    Gdiplus::Bitmap* out = nullptr;
    IShellItemImageFactory* fac = nullptr;
    if (SUCCEEDED(item->QueryInterface(kFactoryIID, (void**)&fac)) && fac) {
        SIZE sz = { 48, 48 };
        HBITMAP hb = nullptr;
        if (SUCCEEDED(fac->GetImage(sz, SIIGBF_ICONONLY, &hb)) && hb) {
            out = BitmapFromHBITMAP32(hb);
            DeleteObject(hb);
        }
        fac->Release();
    }
    return out;
}

// 快捷方式（尤其是应用商店/MSIX 应用）：直接按 .lnk 文件去解析只会得到白纸，
// 必须顺着快捷方式拿到目标的 IDList，再让 shell 按那个 IDList 出图标。
static Gdiplus::Bitmap* TryShellLinkTargetImage(const std::wstring& path) {
    if (path.size() < 5) return nullptr;
    if (_wcsicmp(path.c_str() + path.size() - 4, L".lnk") != 0) return nullptr;

    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IShellLinkW, (void**)&sl)) || !sl) return nullptr;

    Gdiplus::Bitmap* out = nullptr;
    IPersistFile* pf = nullptr;
    if (SUCCEEDED(sl->QueryInterface(IID_IPersistFile, (void**)&pf)) && pf) {
        if (SUCCEEDED(pf->Load(path.c_str(), STGM_READ))) {
            // 先看快捷方式自己指定的图标（资源管理器桌面画的就是这一张）。
            // 像用 electron.exe 跑起来的应用，目标 exe 的图标是通用的原子标，
            // 但快捷方式上挂了自定义 icon.ico —— 桌面显示正常、只看目标就错了。
            wchar_t icoPath[MAX_PATH] = {0};
            int icoIdx = 0;
            if (SUCCEEDED(sl->GetIconLocation(icoPath, MAX_PATH, &icoIdx)) && icoPath[0] &&
                GetFileAttributesW(icoPath) != INVALID_FILE_ATTRIBUTES) {
                HICON big = nullptr;
                if (ExtractIconExW(icoPath, icoIdx, &big, nullptr, 1) > 0 && big) {
                    out = BitmapFromHICON32(big);
                    DestroyIcon(big);
                }
            }

            PIDLIST_ABSOLUTE pidl = nullptr;
            HRESULT hidl = sl->GetIDList(&pidl);
            if (!out && SUCCEEDED(hidl) && pidl) {
                // 先按 PIDL 走 shell 的传统取图标路径（和资源管理器同一套）
                SHFILEINFOW sfi;
                ZeroMemory(&sfi, sizeof(sfi));
                if (SHGetFileInfoW((LPCWSTR)pidl, 0, &sfi, sizeof(sfi),
                                   SHGFI_PIDL | SHGFI_SYSICONINDEX) && sfi.iIcon >= 0) {
                    out = IconFromImageList((int)sfi.iIcon);
                }
                if (!out) {
                    IShellItem* item = nullptr;
                    if (SUCCEEDED(SHCreateItemFromIDList(pidl, IID_IShellItem, (void**)&item)) && item) {
                        out = ImageFromShellItem(item);
                        item->Release();
                    }
                }
                ILFree(pidl);
            }
        }
        pf->Release();
    }
    sl->Release();
    return out;
}

static Gdiplus::Bitmap* TryShellItemImage(const std::wstring& path) {
    IShellItem* item = nullptr;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_IShellItem, (void**)&item)) || !item)
        return nullptr;
    Gdiplus::Bitmap* out = ImageFromShellItem(item);
    item->Release();
    return out;
}

Gdiplus::Bitmap* IconCache::Get(const std::wstring& path) {
    auto it = bmp_.find(path);
    if (it != bmp_.end()) return it->second;

    Gdiplus::Bitmap* bmp = nullptr;
    if (path.empty()) return nullptr;

    SHFILEINFOW sfi;
    ZeroMemory(&sfi, sizeof(sfi));
    int iIcon = -1;

    if (IsVirtualPath(path)) {
        // 虚拟项（此电脑 / 回收站等）：先把 CLSID 字符串解析成 PIDL
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr)) && pidl) {
            if (SHGetFileInfoW((LPCWSTR)pidl, 0, &sfi, sizeof(sfi),
                               SHGFI_PIDL | SHGFI_SYSICONINDEX | SHGFI_LINKOVERLAY))
                iIcon = sfi.iIcon;
            CoTaskMemFree(pidl);
        }
        bmp = IconFromImageList(iIcon);
    } else if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        // 快捷方式优先顺着"目标 IDList"解析：应用商店(MSIX)那种空目标的 .lnk
        // 直接按文件取图标只会得到一张白纸
        bool isLnk = path.size() > 4 && _wcsicmp(path.c_str() + path.size() - 4, L".lnk") == 0;
        if (isLnk) bmp = TryShellLinkTargetImage(path);

        if (!bmp) {
            if (SHGetFileInfoW(path.c_str(), 0, &sfi, sizeof(sfi),
                               SHGFI_SYSICONINDEX | SHGFI_LINKOVERLAY))
                iIcon = sfi.iIcon;
            // 首选系统图标列表里的 HICON —— 这就是桌面正在画的那一张，边缘 alpha 完美。
            if (iIcon >= 0 && iIcon != GenericFileIconIndex())
                bmp = IconFromImageList(iIcon);
        }
        if (!bmp) bmp = TryShellItemImage(path);
        if (!bmp && iIcon >= 0) bmp = IconFromImageList(iIcon);   // 实在不行就用白纸，别留空格
        if (!bmp) Log(L"图标: 取不到 %ls", path.c_str());
    }

    bmp_[path] = bmp;      // 失败也缓存，避免每帧重试
    return bmp;
}

bool IconCache::Launch(const std::wstring& path) {
    if (path.empty()) return false;
    if (!IsVirtualPath(path) && GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        Log(L"打开失败: 文件不存在 %ls", path.c_str());
        return false;
    }
    HINSTANCE r = ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    Log(L"打开 %ls rc=%ld", path.c_str(), (long)(INT_PTR)r);
    return (INT_PTR)r > 32;
}
