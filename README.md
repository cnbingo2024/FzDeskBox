# 桌面盒子 · FzDeskBox

把散落在桌面上的图标收进半透明的「玻璃盒子」，桌面只留盒子。

Windows 桌面整理工具，**C++17 + Win32 原生 + GDI+**，编译出来是**一个约 1 MB 的单文件 exe**，不依赖 .NET、Electron、VC 运行库。

![玻璃盒子](docs/screenshots/box-glass.jpg)

## 特性

- **玻璃质感盒子**：半透明磨砂 + 圆角 + 分层阴影，可调透明度、圆角、主题色（6 套预设：石墨黑 / 深海蓝 / 松石绿 / 暖沙棕 / 暮光紫 / 浅雾灰）。
- **真正的桌面图标收纳**：不是自建列表，而是把桌面真图标「停车」到屏幕外，由盒子自绘同一枚图标；盒子里的拖动、框选、双击、右键菜单都是原生体验。
- **一键放回桌面**：退出程序或点「放回桌面」，盒内文件全部回到桌面原位，不会丢。
- **多盒子 / 多标签**：一个桌面可以放多个盒子，各自命名、各自配色；盒子可贴边吸附、可折叠卷起、可改大小。
- **自适应缩放**：所有像素常量按 100% 设计值写，运行期乘缩放比，150% / 200% 高 DPI 屏幕上盒子与图标同样清晰。
- **在线更新**：**启动后自动检查**（后台线程、每天最多一次、有新版才提示），也可以在托盘「检查更新」手动查；走系统代理拉取清单、比对版本、下载新 exe、自我替换并重启，升级失败会重试并保留更新包。
- **关于我们的软件反馈**：一键直达反馈页，自动带上产品、版本、系统信息。

## 截图

| 盒子与玻璃质感 | 图标网格 | 设置 |
| --- | --- | --- |
| ![](docs/screenshots/box-grid.jpg) | ![](docs/screenshots/settings.jpg) | ![](docs/screenshots/about.png) |

## 下载

- 官网下载页：<https://tools.80pm.com/fzdeskbox/>
- 安装版（Inno Setup，简体中文向导，带卸载）：`桌面盒子_v23.2.4_安装包.exe`
- 绿色版（解压即用）：`FzDeskBox-23.2.4.zip`

系统要求：Windows 10 / 11 x64。

## 从源码构建

需要 MinGW-w64（g++ 支持 C++17）与 Inno Setup 6（只在打安装包时需要）。

```powershell
# 编译单文件 exe（产物在 app\FeiZhuoDeskBox.exe）
pwsh -File src\build.ps1

# 打安装包（产物在项目根目录：桌面盒子_v<版本>_安装包.exe）
& "C:\Program Files (x86)\Inno Setup 6\ISCC.exe" src\installer\setup.iss
```

源码结构见 [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md)。

## 目录

```
src/             C++ 源码（主窗口、覆盖层、图标、配置、更新器、安装脚本）
app/             打包用的壳：图标、package.json、更新清单
site/            官方下载页（静态 HTML/CSS）
docs/            开发文档与截图
```

## 命令行自测参数

程序内置了一批自测开关，方便无界面验证：

```text
--version                 打印版本与官网
--about-shot <png>        渲染「关于我们」窗口截图
--render <png>            离屏渲染盒子并导出
--icon-test <lnk> <png>   验证图标提取
--track-test start        上报一次使用统计
--feedback-url            打印反馈地址
```

## 隐私

盒子配置与日志只存在本机 `%APPDATA%\FeiZhuoDeskBox\`，不上传任何桌面文件名。仅「使用统计」会上报匿名机器码哈希与版本号，用于了解有多少人在用；「关于我们」里可查看官网。

## 许可

MIT License，见 [LICENSE](LICENSE)。「飞卓软件 / FzDesker」为作者标识。

## 链接

- 官网：<https://www.80pm.com>
- 产品页：<https://tools.80pm.com/fzdeskbox/>
- 反馈：<https://tools.80pm.com/feedback.php?product=fzdeskbox&from=web>
