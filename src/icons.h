// icons.h —— 图标缓存：按“文件全路径”取图标位图与显示名
// v5 起盒内图标是真正的文件（被搬进盒子的文件夹），所以一切以路径为准。
#pragma once
#include "common.h"

class IconCache {
public:
    ~IconCache();

    void Clear();                                    // 释放位图
    void Invalidate();                               // 文件增删后重建显示名缓存
    // 只让“桌面显示名 -> 路径”这张表失效（文件搬家后桌面变了），
    // 已经取到的图标位图留着 —— 否则有些快捷方式换了目录就解析不出图标，会变白纸
    void DropDesktopMap() { built_ = false; deskMap_.clear(); }

    // 文件从 from 搬到 to 之后，把已经取好的图标/显示名接力过去
    void TakeCache(const std::wstring& from, const std::wstring& to);

    Gdiplus::Bitmap* Get(const std::wstring& path);       // 图标位图（失败返回 nullptr）
    const std::wstring& DisplayName(const std::wstring& path);  // 显示名（快捷方式去掉 .lnk）
    bool Launch(const std::wstring& path);                // 用系统默认方式打开

    // 桌面上的显示名 -> 真实路径（迁移旧配置、认领桌面图标时用）
    std::wstring PathOfDesktopName(const std::wstring& displayName);

private:
    void BuildDesktopMap();

    std::map<std::wstring, std::wstring>     deskMap_;   // 桌面显示名 -> 路径
    std::map<std::wstring, Gdiplus::Bitmap*> bmp_;       // 路径 -> 图标
    std::map<std::wstring, std::wstring>     disp_;      // 路径 -> 显示名
    bool built_ = false;
};
