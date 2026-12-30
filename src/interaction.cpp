// interaction.cpp —— 钩子与菜单实现
// 说明：低级鼠标钩子由系统在安装它的线程里回调，必须“快进快出”，
//      所以这里只做状态更新 + PostMessage，真正的重绘/弹菜单/落盘都交给主消息循环。
#include "interaction.h"
#include <shlobj.h>
#include <shlwapi.h>

Interaction* Interaction::s_self = nullptr;
HHOOK        Interaction::s_hook = nullptr;
HHOOK        Interaction::s_kb   = nullptr;

void Interaction::Install(App* app) {
    app_ = app;
    s_self = this;
    if (!s_hook) {
        s_hook = SetWindowsHookExW(WH_MOUSE_LL, HookProc, GetModuleHandleW(nullptr), 0);
        if (!s_hook) Log(L"Hook 安装失败 err=%u", GetLastError());
        else         Log(L"Hook 安装成功");
    }
    if (!s_kb) {
        s_kb = SetWindowsHookExW(WH_KEYBOARD_LL, KbProc, GetModuleHandleW(nullptr), 0);
        Log(s_kb ? L"键盘钩子安装成功" : L"键盘钩子安装失败 err=%u", GetLastError());
    }
}

void Interaction::Uninstall() {
    if (s_hook) { UnhookWindowsHookEx(s_hook); s_hook = nullptr; }
    if (s_kb)   { UnhookWindowsHookEx(s_kb);   s_kb = nullptr; }
    s_self = nullptr;
}

bool Interaction::IsDesktopPoint(POINT pt) {
    HWND h = WindowFromPoint(pt);
    if (!h) return false;
    wchar_t cls[64] = {0};
    GetClassNameW(h, cls, 64);
    if (!wcscmp(cls, L"SysListView32") || !wcscmp(cls, L"Progman") ||
        !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"SHELLDLL_DefView"))
        return true;

    HWND root = GetAncestor(h, GA_ROOT);
    if (!root) return false;
    GetClassNameW(root, cls, 64);
    return !wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW");
}

// ---------------------------------------------------------------- 键盘钩子（v18）
// 只在我们"该管"的时候吞键：有图标被选中 + 前台是桌面（或我们的覆盖层）。
// 切到别的程序时前台不是桌面，键盘完全不拦，不会影响你正常打字。
bool Interaction::IsDesktopForeground() {
    HWND fg = GetForegroundWindow();
    if (!fg) return true;
    wchar_t cls[64] = {0};
    GetClassNameW(fg, cls, 64);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") ||
        !wcscmp(cls, L"SysListView32") || !wcscmp(cls, L"SHELLDLL_DefView") ||
        !wcscmp(cls, L"FeiZhuoDeskBoxOverlay"))
        return true;
    HWND root = GetAncestor(fg, GA_ROOT);
    if (!root) return false;
    GetClassNameW(root, cls, 64);
    return !wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW");
}

bool Interaction::OnKey(WPARAM wp, const KBDLLHOOKSTRUCT* ks) {
    if (!app_ || mode_ != Mode::None) return false;
    const AppConfig& c = app_->Config();
    if (c.selBox == 0 || c.selIdx.empty()) return false;
    if (!IsDesktopForeground()) return false;

    bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    HWND host = app_->Host();
    if (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN) {
        switch (ks->vkCode) {
            case 'A':
                if (!ctrl) return false;
                if (host) PostMessageW(host, WM_DESKBOX_KEYACTION, 2, 0);
                return true;
            case VK_DELETE:
                if (ctrl) return false;                 // Ctrl+Delete 留给系统
                if (host) PostMessageW(host, WM_DESKBOX_KEYACTION, 1, 0);
                return true;
            case VK_LEFT:
                if (host) PostMessageW(host, WM_DESKBOX_KEYACTION, 3, MAKELONG((short)-1, 0));
                return true;
            case VK_RIGHT:
                if (host) PostMessageW(host, WM_DESKBOX_KEYACTION, 3, MAKELONG((short)1, 0));
                return true;
            case VK_UP:
                if (host) PostMessageW(host, WM_DESKBOX_KEYACTION, 3, MAKELONG(0, (short)-1));
                return true;
            case VK_DOWN:
                if (host) PostMessageW(host, WM_DESKBOX_KEYACTION, 3, MAKELONG(0, (short)1));
                return true;
            case VK_ESCAPE:
                if (host) PostMessageW(host, WM_DESKBOX_KEYACTION, 4, 0);
                return true;
            default: return false;
        }
    }
    return false;
}

LRESULT CALLBACK Interaction::KbProc(int nCode, WPARAM wp, LPARAM lp) {
    if (nCode == HC_ACTION && s_self) {
        if (s_self->OnKey(wp, (const KBDLLHOOKSTRUCT*)lp)) return 1;
    }
    return CallNextHookEx(s_kb, nCode, wp, lp);
}

LRESULT CALLBACK Interaction::HookProc(int nCode, WPARAM wp, LPARAM lp) {
    if (nCode == HC_ACTION && s_self) {
        MSLLHOOKSTRUCT* ms = (MSLLHOOKSTRUCT*)lp;
        if (wp == WM_MOUSEMOVE || wp == WM_LBUTTONDOWN || wp == WM_LBUTTONUP ||
            wp == WM_RBUTTONDOWN || wp == WM_RBUTTONUP) {
            if (s_self->OnMouse(wp, ms)) return 1;   // 吞掉该事件
        }
    }
    return CallNextHookEx(s_hook, nCode, wp, lp);
}

// 设置鼠标光标：拉伸边缘给双向箭头，图标上给手型，拖动时给移动箭头。
// 低级钩子里 SetCursor 之后，桌面窗口处理消息时还会把光标改回箭头，
// 所以再 Post 一条消息让主线程补设一次（后设的生效）。
void Interaction::SetCursorFor(POINT pt, bool dragging) {
    LPCWSTR idc = IDC_ARROW;
    if (dragging) {
        idc = (mode_ == Mode::DragIcon) ? IDC_HAND : IDC_SIZEALL;
    } else if (app_) {
        HitPart hp = HIT_NONE;
        int hid = app_->Canvas().HitTest(pt, &hp);
        if (hid) {
            idc = CursorIdForPart(hp);
            if (hp == HIT_BODY && app_->HitIconIndex(hid, pt) >= 0) idc = IDC_HAND;
        }
    }
    cursor_ = LoadCursorW(nullptr, idc);
    ::SetCursor(cursor_);
    if (app_ && app_->Host()) PostMessageW(app_->Host(), WM_DESKBOX_CURSOR, 0, 0);
}

// 框选矩形：从按下的点拉到当前点（屏幕坐标），再交给 App 求交集选中
void Interaction::UpdateRubber(POINT pt, bool additive) {
    if (!app_) return;
    Box* b = app_->Config().Find(boxId_);
    if (!b) return;
    RECT r;
    r.left   = min((int)pt.x, (int)grab_.x);
    r.top    = min((int)pt.y, (int)grab_.y);
    r.right  = max((int)pt.x, (int)grab_.x) + 1;
    r.bottom = max((int)pt.y, (int)grab_.y) + 1;
    app_->Config().rubber   = true;
    app_->Config().rubberRc = r;
    app_->RubberSelect(boxId_, r, additive);
    if (app_->Host()) PostMessageW(app_->Host(), WM_DESKBOX_PAINT, 0, 0);
}

bool Interaction::OnMouse(WPARAM wp, const MSLLHOOKSTRUCT* ms) {
    if (!app_) return false;
    POINT pt = ms->pt;

    // ---------------- 拖拽 / 改大小 进行中
    if (mode_ != Mode::None) {
        Box* b = app_->Config().Find(boxId_);
        if (!b) { mode_ = Mode::None; app_->dragging = false; return false; }

        // ---- 按下后还没决定是“点”还是“拖”
        if (mode_ == Mode::Press) {
            if (wp == WM_MOUSEMOVE) {
                int dx = pt.x - grab_.x, dy = pt.y - grab_.y;
                if (abs(dx) >= 4 || abs(dy) >= 4) {
                    if (iconIdx_ >= 0) {
                        // 图标上按住拖 -> 拖这个图标（拖出盒子 = 放回桌面）
                        mode_ = Mode::DragIcon;
                        app_->Config().dragBox = boxId_;
                        app_->Config().dragIdx = iconIdx_;
                        app_->Config().dragPt  = pt;
                        app_->dragging = true;
                    } else if (part_ == HIT_BODY && !b->collapsed && !b->IsText() &&
                               !b->IsMapped() && !b->locked) {
                        // 内容区空白处按住拖 -> 拉出选择框（框选，v18）
                        mode_ = Mode::Rubber;
                        rubberAdd_ = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                        app_->Config().rubber = true;
                        app_->Config().rubberRc = RECT{ pt.x, pt.y, pt.x + 1, pt.y + 1 };
                        app_->dragging = true;
                        UpdateRubber(pt, rubberAdd_);
                        SetCursorFor(pt, true);
                        if (app_->Host()) PostMessageW(app_->Host(), WM_DESKBOX_PAINT, 0, 0);
                        return false;
                    } else {
                        // 其它情况（锁定盒子的空白处 / 便签 / 映射盒子）-> 拖整个盒子
                        mode_ = Mode::Move;
                        app_->dragging = true;
                        OffsetRect(&b->rc, dx, dy);
                    }
                    SetCursorFor(pt, true);
                    if (app_->Host()) PostMessageW(app_->Host(), WM_DESKBOX_PAINT, 0, 0);
                }
                return false;
            }
            if (wp == WM_LBUTTONUP) {
                mode_ = Mode::None;
                app_->dragging = false;
                if (iconIdx_ >= 0) {
                    // 单击 = 选中（和桌面一样）；按住 Ctrl 再点 = 加减选
                    bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                    app_->SelectIcon(boxId_, iconIdx_, ctrl);
                } else {
                    app_->ClearSelection();
                }
                iconIdx_ = -1;
                return true;
            }
            if (wp == WM_RBUTTONDOWN || wp == WM_RBUTTONUP) return true;
            return true;
        }

        // ---- 框选中（内容区空白处拉出来的选择框）
        if (mode_ == Mode::Rubber) {
            if (wp == WM_MOUSEMOVE) {
                UpdateRubber(pt, rubberAdd_);
                return false;                 // 放行移动，光标才跟得上
            }
            if (wp == WM_LBUTTONUP) {
                UpdateRubber(pt, rubberAdd_);
                mode_ = Mode::None;
                app_->dragging = false;
                app_->Config().rubber = false;
                if (app_->Host()) PostMessageW(app_->Host(), WM_DESKBOX_PAINT, 0, 0);
                return true;
            }
            if (wp == WM_RBUTTONDOWN || wp == WM_RBUTTONUP) return true;
            return true;
        }

        // ---- 正在拖动图标
        if (mode_ == Mode::DragIcon) {
            if (wp == WM_MOUSEMOVE) {
                app_->Config().dragPt = pt;
                app_->dragging = true;
                SetCursorFor(pt, true);
                if (app_->Host()) PostMessageW(app_->Host(), WM_DESKBOX_PAINT, 0, 0);
                return false;
            }
            if (wp == WM_LBUTTONUP) {
                int bid = boxId_, idx = iconIdx_;
                mode_ = Mode::None;
                iconIdx_ = -1;
                app_->dragging = false;
                app_->Config().dragIdx = -1;
                app_->DropIcon(bid, idx, pt);
                return true;
            }
            if (wp == WM_RBUTTONDOWN || wp == WM_RBUTTONUP) return true;
            return true;
        }

        if (wp == WM_MOUSEMOVE) {
            int dx = pt.x - grab_.x;
            int dy = pt.y - grab_.y;
            RECT nr = startRc_;
            if (mode_ == Mode::Move) {
                OffsetRect(&nr, dx, dy);
                // 对齐吸附：和别的盒子的边/中线、屏幕工作区对齐，靠上了就贴齐并画辅助线
                app_->SnapToGuides(nr, boxId_, 8);
            } else {
                switch (part_) {
                    case HIT_L:  nr.left  += dx; break;
                    case HIT_R:  nr.right += dx; break;
                    case HIT_T:  nr.top   += dy; break;
                    case HIT_B:  nr.bottom+= dy; break;
                    case HIT_TL: nr.left  += dx; nr.top    += dy; break;
                    case HIT_TR: nr.right += dx; nr.top    += dy; break;
                    case HIT_BL: nr.left  += dx; nr.bottom += dy; break;
                    case HIT_BR: nr.right += dx; nr.bottom += dy; break;
                    default: break;
                }
                if (RectW(nr) < kMinBoxW) {
                    if (part_ == HIT_L || part_ == HIT_TL || part_ == HIT_BL) nr.left = nr.right - kMinBoxW;
                    else nr.right = nr.left + kMinBoxW;
                }
                if (RectH(nr) < kMinBoxH) {
                    if (part_ == HIT_T || part_ == HIT_TL || part_ == HIT_TR) nr.top = nr.bottom - kMinBoxH;
                    else nr.bottom = nr.top + kMinBoxH;
                }
            }
            b->rc = nr;
            app_->dragging = true;
            SetCursorFor(pt, true);
            static int dbgMove = 0;
            if (dbgMove < 12) {
                Log(L"钩子 move pt=(%d,%d) mode=%d rc=(%d,%d)-(%d,%d)",
                    pt.x, pt.y, (int)mode_, (int)nr.left, (int)nr.top, (int)nr.right, (int)nr.bottom);
                ++dbgMove;
            }
            if (app_->Host()) PostMessageW(app_->Host(), WM_DESKBOX_PAINT, 0, 0);
            // 注意：这里必须返回 false（放行 MOUSEMOVE）。
            // 低级钩子吞掉 MOUSEMOVE 会让系统不再更新光标位置，导致拖一下就“卡住不动”，
            // 表现就是用户说的“盒子拖不动”。桌面没收到 LBUTTONDOWN，所以放行移动是安全的。
            return false;
        }
        if (wp == WM_LBUTTONUP) {
            int id = boxId_;
            mode_ = Mode::None;
            app_->dragging = false;
            app_->Config().alignLines.clear();      // 松手后辅助线消失
            Log(L"钩子 up boxId=%d rc=(%d,%d)-(%d,%d)", id,
                (int)b->rc.left, (int)b->rc.top, (int)b->rc.right, (int)b->rc.bottom);
            if (app_->Host()) PostMessageW(app_->Host(), WM_DESKBOX_DRAGEND, (WPARAM)id, 0);
            return true;
        }
        if (wp == WM_RBUTTONDOWN || wp == WM_RBUTTONUP) return true;
        return true;
    }

    // ---------------- 空闲状态
    {
        // 诊断：记录鼠标按下时钩子的判定结果（前 20 次），便于定位“拖不动”类问题
        static int dbgDown = 0;
        if (wp == WM_LBUTTONDOWN && dbgDown < 20) {
            HitPart p2 = HIT_NONE;
            int id2 = app_->Canvas().HitTest(pt, &p2);
            Log(L"钩子 LDown pt=(%d,%d) isDesktop=%d hitId=%d part=%d",
                pt.x, pt.y, (int)IsDesktopPoint(pt), id2, (int)p2);
            ++dbgDown;
        }
    }

    // ---------------- 从桌面往盒子里拖东西
    // 和"往资源管理器文件夹里拖文件"一样：鼠标进入某个盒子 -> 该盒子变成玻璃接收区
    // （几乎全透明，绝不遮挡下面跟着鼠标的图标）；松手立刻收进盒子。
    // 只有"在盒子外面按下"才算桌面拖拽，否则点盒内图标会误触发接收态。
    if (wp == WM_LBUTTONDOWN) {
        HitPart hpD = HIT_NONE;
        int hidD = app_->Canvas().HitTest(pt, &hpD);
        app_->deskDragging = (hidD == 0);
        app_->deskDownPt = pt;
        app_->dropArmed = false;
        app_->SetDropHover(0);
    } else if (wp == WM_LBUTTONUP) {
        if (app_->deskDragging) {
            HitPart hp3 = HIT_NONE;
            int hid3 = app_->Canvas().HitTest(pt, &hp3);
            bool into = (hid3 != 0 && hp3 == HIT_BODY);
            app_->deskDragging = false;
            if (app_->dropArmed) { app_->dropArmed = false; app_->EndDropModeSoon(); }
            if (into) {
                // 放到主窗口里做：跨进程读桌面选中项不能占着低级钩子（会触发钩子超时被系统踢掉）
                if (app_->Host()) PostMessageW(app_->Host(), WM_DESKBOX_QUICK_SYNC, (WPARAM)hid3, 0);
            } else {
                app_->SetDropHover(0);
            }
        }
    } else if (wp == WM_MOUSEMOVE && app_->deskDragging) {
        // 真开始拖了（位移超过 4px）才打开系统拖放接收，避免单纯点桌面也去改窗口属性
        if (!app_->dropArmed) {
            int dx = pt.x - app_->deskDownPt.x, dy = pt.y - app_->deskDownPt.y;
            if (abs(dx) >= 4 || abs(dy) >= 4) {
                app_->dropArmed = true;
                app_->BeginDropMode();
            }
        }
        HitPart hp2 = HIT_NONE;
        int hid = app_->Canvas().HitTest(pt, &hp2);
        bool canDrop = (hid != 0 && hp2 == HIT_BODY);
        app_->SetDropHover(canDrop ? hid : 0, pt);
    }

    if (!IsDesktopPoint(pt)) return false;

    // 滚轮：在盒子上滚就滚盒内内容（内容没超出时什么也不做）
    if (wp == WM_MOUSEWHEEL) {
        HitPart hw = HIT_NONE;
        int wid = app_->Canvas().HitTest(pt, &hw);
        if (wid && (hw == HIT_BODY || hw == HIT_HEADER)) {
            int delta = GET_WHEEL_DELTA_WPARAM(ms->mouseData) / WHEEL_DELTA;
            if (delta != 0) app_->ScrollBox(wid, -delta);
            return true;
        }
        return false;
    }

    HitPart part = HIT_NONE;
    int id = app_->Canvas().HitTest(pt, &part);
    if (!id) {
        if (wp == WM_MOUSEMOVE && cursor_ && cursor_ != LoadCursorW(nullptr, IDC_ARROW)) {
            cursor_ = LoadCursorW(nullptr, IDC_ARROW);
            ::SetCursor(cursor_);
        }
        return false;
    }

    // 空闲悬停：拉伸边缘显示双向箭头，图标上显示手型
    if (wp == WM_MOUSEMOVE) {
        SetCursorFor(pt, false);
        return false;
    }
    Box* b = app_->Config().Find(id);
    if (!b) return false;

    if (wp == WM_LBUTTONDOWN) {
        // 右上角折叠/展开按钮
        if (part == HIT_CLOSE) {
            lastDownTick_ = 0;
            lastDownBox_  = 0;
            app_->ToggleCollapse(id);
            return true;
        }
        if (part == HIT_HEADER) {
            DWORD now = GetTickCount();
            bool dbl = (id == lastDownBox_) && (now - lastDownTick_ < GetDoubleClickTime()) &&
                       (abs(pt.x - lastDownPt_.x) < 6) && (abs(pt.y - lastDownPt_.y) < 6);
            if (dbl) {
                lastDownTick_ = 0;
                lastDownBox_  = 0;
                app_->ToggleCollapse(id);
                return true;
            }
            lastDownTick_ = now;
            lastDownBox_  = id;
            lastDownPt_   = pt;

            // 锁定只禁止拖动盒子，双击折叠等操作照旧
            if (b->locked) return true;

            mode_  = Mode::Move;
            boxId_ = id;
            grab_  = pt;
            startRc_ = b->rc;
            app_->dragging = true;
            return true;
        }
        // 多标签：点标签切页（双击重命名）
        if (part == HIT_TAB) {
            int tab = b->TabIndexAt(pt);
            DWORD now = GetTickCount();
            bool dbl = (id == lastDownBox_) && (now - lastDownTick_ < GetDoubleClickTime()) &&
                       (abs(pt.x - lastDownPt_.x) < 6) && (abs(pt.y - lastDownPt_.y) < 6) &&
                       tab >= 0 && tab == lastDownTab_;
            lastDownTick_ = now;
            lastDownBox_  = id;
            lastDownTab_  = tab;
            lastDownIcon_ = -1;
            lastDownPt_   = pt;
            if (dbl) {
                lastDownTick_ = 0; lastDownBox_ = 0; lastDownTab_ = -1;
                std::wstring name = b->tabNames[tab];
                if (PromptRename(app_->Host(), name)) app_->RenameTab(id, tab, name);
                return true;
            }
            app_->SwitchTab(id, tab);
            return true;
        }
        if (part != HIT_BODY && part != HIT_NONE && !b->locked) {
            mode_  = Mode::Resize;
            boxId_ = id;
            part_  = part;
            grab_  = pt;
            startRc_ = b->rc;
            app_->dragging = true;
            return true;
        }
        // 内容区：单击选中 / 双击打开 / 按住拖图标（拖出盒子 = 放回桌面）/ 空白处按住拖盒子
        if (part == HIT_BODY) {
            int idx = app_->HitIconIndex(id, pt);
            DWORD now = GetTickCount();
            bool dblAny = (id == lastDownBox_) && (now - lastDownTick_ < GetDoubleClickTime()) &&
                          (abs(pt.x - lastDownPt_.x) < 6) && (abs(pt.y - lastDownPt_.y) < 6);
            // 文字盒子：双击内容区直接进编辑
            if (dblAny && b->IsText()) {
                lastDownTick_ = 0; lastDownBox_ = 0; lastDownIcon_ = -1;
                EditNote(id);
                return true;
            }
            bool dbl = dblAny && idx >= 0 && idx == lastDownIcon_;
            if (dbl) {
                lastDownTick_ = 0;
                lastDownBox_  = 0;
                lastDownIcon_ = -1;
                // 映射盒子里双击文件夹：进这个文件夹（可后退），不是另开资源管理器
                if (b->IsMapped() && idx >= 0 && idx < (int)b->icons.size() &&
                    (GetFileAttributesW(b->icons[idx].c_str()) & FILE_ATTRIBUTE_DIRECTORY))
                    app_->EnterMappedFolder(id, idx);
                else
                    app_->OpenIcon(id, idx);
                return true;
            }
            lastDownTick_ = now;
            lastDownBox_  = id;
            lastDownIcon_ = idx;
            lastDownPt_   = pt;

            boxId_   = id;
            grab_    = pt;
            startRc_ = b->rc;
            iconIdx_ = idx;
            // 锁定只锁盒子本身：图标照样能点、能选、能拖出去，只是空白处不再能拖盒子
            if (b->locked && idx < 0) { mode_ = Mode::None; return true; }
            mode_ = Mode::Press;
            app_->dragging = true;      // 按住期间别让后台整理动桌面
            return true;
        }
        return false;
    }

    if (wp == WM_RBUTTONDOWN) {
        rBox_ = 0; rIcon_ = -1; rHeader_ = false;
        if (part == HIT_HEADER) { boxId_ = id; rBox_ = id; rHeader_ = true; return true; }
        if (part == HIT_BODY) {
            // 内容区：点在图标上弹图标菜单，点空白处弹盒子菜单
            rBox_    = id;
            rHeader_ = false;
            rIcon_   = app_->HitIconIndex(id, pt);
            return true;
        }
        if (part == HIT_CLOSE) return true;
        if (part == HIT_TAB) {
            // 标签条右键：这个盒子自己的标签菜单
            int tab = b->TabIndexAt(pt);
            if (tab < 0) return true;
            tabMenuBox_  = id;
            tabMenuTab_  = tab;
            return true;
        }
        return false;
    }
    if (wp == WM_RBUTTONUP) {
        if (tabMenuBox_ != 0 && tabMenuBox_ == id) {
            int bId = tabMenuBox_, tb = tabMenuTab_;
            tabMenuBox_ = 0; tabMenuTab_ = -1;
            if (!app_->Host()) return true;
            POINT at = pt;
            std::wstring name;
            Box* tb2 = app_->Config().Find(bId);
            if (!tb2) return true;
            if (tb >= 0 && tb < tb2->TabCount()) name = tb2->tabNames[tb];

            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, 1, L"新建标签");
            if (name.empty()) AppendMenuW(menu, MF_STRING | MF_GRAYED, 2, L"重命名此标签…");
            else {
                std::wstring m = L"重命名「" + name + L"」…";
                AppendMenuW(menu, MF_STRING, 2, m.c_str());
            }
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            if (tb2->TabCount() <= 1) AppendMenuW(menu, MF_STRING | MF_GRAYED, 3, L"删除此标签（至少留一个）");
            else AppendMenuW(menu, MF_STRING, 3, L"删除此标签（里面的文件放回桌面）");

            HWND host = app_->Host();
            SetForegroundWindow(host);
            int cmd = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN,
                                          at.x, at.y, 0, host, nullptr);
            PostMessageW(host, WM_NULL, 0, 0);
            DestroyMenu(menu);

            if (cmd == 1) app_->AddTabToBox(bId);
            else if (cmd == 2) {
                std::wstring nn = name;
                if (PromptRename(host, nn)) app_->RenameTab(bId, tb, nn);
            } else if (cmd == 3) app_->RemoveTabFromBox(bId, tb);
            return true;
        }
        if (rBox_ != 0 && rBox_ == id) {
            int bId = rBox_, idx = rIcon_;
            bool onHeader = rHeader_;
            rBox_ = 0; rIcon_ = -1; rHeader_ = false;
            boxId_ = 0;
            if (!app_->Host()) return true;
            if (!onHeader && idx >= 0) {
                PostMessageW(app_->Host(), WM_DESKBOX_ICONMENU, (WPARAM)bId,
                             (LPARAM)MAKELPARAM((WORD)idx, 0));
            } else {
                PostMessageW(app_->Host(), WM_DESKBOX_BOXMENU, (WPARAM)bId,
                             MAKELPARAM(pt.x, pt.y));
            }
            return true;
        }
        return false;
    }
    return false;
}

// 屏幕点是否落在某个桌面图标（格子）上
bool Interaction::HitAnyIcon(POINT screen) const {
    DesktopIcons& ic = app_->Icons();
    int cw = app_->Config().cellW, ch = app_->Config().cellH;
    for (auto& it : ic.Items()) {
        POINT sp = it.pt;
        ic.ClientToScreenPt(sp);
        if (screen.x >= sp.x && screen.x < sp.x + cw &&
            screen.y >= sp.y && screen.y < sp.y + ch) return true;
    }
    return false;
}

// ---------------------------------------------------------------- 盒子右键菜单
// ---------------------------------------------------------------- 选文件夹
bool Interaction::PickFolder(HWND owner, const std::wstring& title, std::wstring& out) {
    BROWSEINFOW bi = {0};
    bi.hwndOwner = owner;
    bi.lpszTitle = title.c_str();
    bi.ulFlags   = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_USENEWUI;
    LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return false;
    wchar_t buf[MAX_PATH] = {0};
    bool ok = SHGetPathFromIDListW(pidl, buf) != FALSE;
    CoTaskMemFree(pidl);
    if (ok && buf[0]) { out = buf; return true; }
    return false;
}

void Interaction::ShowBoxMenu(int boxId, POINT pt) {
    if (!app_) return;
    Box* b = app_->Config().Find(boxId);
    if (!b) return;

    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, 1, L"重命名（就地编辑）");
    if (b->IsText()) AppendMenuW(menu, MF_STRING, 14, L"编辑文字（Ctrl+Enter 保存）");
    AppendMenuW(menu, MF_STRING, 2, b->locked ? L"解锁盒子" : L"锁定盒子");
    AppendMenuW(menu, MF_STRING, 3, b->collapsed ? L"展开盒子" : L"卷起盒子");
    AppendMenuW(menu, MF_STRING, 9, b->IsList() ? L"切换为图标视图" : L"切换为列表视图");
    if (!b->IsText()) AppendMenuW(menu, MF_STRING, 15, L"新增标签页");
    if (!b->IsText()) {
        std::wstring rm = b->rule.empty() ? L"设置分类规则…"
                                          : L"设置分类规则…（当前：" + b->rule + L"）";
        if (rm.size() > 90) rm = L"设置分类规则…（已设置）";
        AppendMenuW(menu, MF_STRING, 16, rm.c_str());
    }
    if (!b->IsText()) {
        if (b->IsMapped()) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING | (b->histPos > 0 ? 0 : MF_GRAYED), 22, L"后退");
            AppendMenuW(menu, MF_STRING | (b->histPos + 1 < (int)b->hist.size() ? 0 : MF_GRAYED),
                        23, L"前进");
            AppendMenuW(menu, MF_STRING, 24, L"在资源管理器中打开此文件夹");
            AppendMenuW(menu, MF_STRING, 21, L"取消映射（回到普通盒子）");
        } else {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, 20, L"映射到文件夹…");
        }
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    // 层级：越靠后越在上层（和桌面窗口一样，压住别的盒子）
    AppendMenuW(menu, MF_STRING, 11, L"置于顶层");
    AppendMenuW(menu, MF_STRING, 12, L"置于底层");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    // 往盒子里加东西：放在顶层（藏在子菜单里不容易找到）
    AppendMenuW(menu, MF_STRING, 301, L"添加文件到此盒…");
    AppendMenuW(menu, MF_STRING, 302, L"添加文件夹到此盒…");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    HMENU colors = CreatePopupMenu();
    for (int i = 0; i < kThemeColorCount; ++i)
        AppendMenuW(colors, MF_STRING, 100 + i, kThemeColors[i].name);
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)colors, L"配色");

    HMENU alphaMenu = CreatePopupMenu();
    AppendMenuW(alphaMenu, MF_STRING, 201, L"更透明");
    AppendMenuW(alphaMenu, MF_STRING, 202, L"更不透明");
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)alphaMenu, L"透明度");

    AppendMenuW(menu, MF_STRING | (b->glass ? MF_CHECKED : 0), 210,
                b->glass ? L"毛玻璃外观（已开启）" : L"毛玻璃外观（苹果风）");

    AppendMenuW(menu, MF_STRING, 4, L"整理此盒图标");
    if (b->HasIcons()) {
        HMENU sm = CreatePopupMenu();
        AppendMenuW(sm, MF_STRING, 701, L"名称");
        AppendMenuW(sm, MF_STRING, 702, L"类型（扩展名）");
        AppendMenuW(sm, MF_STRING, 703, L"修改时间（新的在前）");
        AppendMenuW(sm, MF_STRING, 704, L"大小（大的在前）");
        AppendMenuW(menu, MF_POPUP, (UINT_PTR)sm, L"排序方式");
    }
    AppendMenuW(menu, MF_STRING, 8, L"高度贴合图标");
    AppendMenuW(menu, MF_STRING, 6, L"分离：把本盒图标放回桌面");
    AppendMenuW(menu, MF_STRING, 13, L"全部分离：所有盒子图标放回桌面");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 5, L"删除盒子（图标放回桌面）");

    HWND host = app_->Host();
    if (host) SetForegroundWindow(host);
    int cmd = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN,
                                  pt.x, pt.y, 0, host, nullptr);
    if (host) PostMessageW(host, WM_NULL, 0, 0);
    DestroyMenu(menu);

    if (cmd == 0) return;

    if (cmd == 1) {
        InlineRename(boxId);
    } else if (cmd == 2) {
        b->locked = !b->locked;
        app_->Save();
        app_->Canvas().Paint(true);
    } else if (cmd == 3) {
        app_->ToggleCollapse(boxId);
    } else if (cmd == 4) {
        app_->ArrangeAll();
    } else if (cmd == 8) {
        app_->FitHeight(*b);
        app_->Save();
        app_->Canvas().Paint(true);
    } else if (cmd == 6) {
        app_->ReturnBoxIcons(boxId);
    } else if (cmd == 5) {
        app_->DeleteBox(boxId);
    } else if (cmd >= 100 && cmd < 100 + kThemeColorCount) {
        b->color = kThemeColors[cmd - 100].rgb;
        app_->Save();
        app_->Canvas().Paint(true);
    } else if (cmd == 201) {
        b->alpha = max(40, b->alpha - 20);
        app_->Save();
        app_->Canvas().Paint(true);
    } else if (cmd == 202) {
        b->alpha = min(230, b->alpha + 20);
        app_->Save();
        app_->Canvas().Paint(true);
    } else if (cmd == 210) {
        app_->SetBoxGlass(boxId, b->glass == 0);
    } else if (cmd == 301) {
        app_->AddShortcutToBox(boxId, false, host);
    } else if (cmd == 302) {
        app_->AddShortcutToBox(boxId, true, host);
    } else if (cmd == 9) {
        app_->SetViewMode(boxId, b->IsList() ? 0 : 1);
    } else if (cmd == 11) {
        app_->BringToFront(boxId);
    } else if (cmd == 12) {
        app_->SendToBack(boxId);
    } else if (cmd == 13) {
        app_->DetachAll();
    } else if (cmd == 14) {
        EditNote(boxId);
    } else if (cmd == 15) {
        app_->AddTabToBox(boxId);
    } else if (cmd == 16) {
        std::wstring rule = b->rule;
        std::wstring hint;
        if (PromptRename(app_->Host(), rule)) app_->SetRule(boxId, rule);
    } else if (cmd == 20) {
        std::wstring dir;
        if (PickFolder(app_->Host(), L"选择要映射到这个盒子的文件夹", dir))
            app_->SetBoxPath(boxId, dir);
    } else if (cmd == 21) {
        app_->UnmapBox(boxId);
    } else if (cmd == 22) {
        app_->BoxNavigate(boxId, -1);
    } else if (cmd == 23) {
        app_->BoxNavigate(boxId, +1);
    } else if (cmd >= 701 && cmd <= 704) {
        app_->SortBoxIcons(boxId, cmd - 701);
    } else if (cmd == 24 && b->IsMapped()) {
        ShellExecuteW(app_->Host(), L"open", b->path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

// ---------------------------------------------------------------- 图标右键菜单
// 和桌面上右键一个图标差不多：打开、打开文件所在位置、放回桌面
void Interaction::ShowIconMenu(int boxId, int index, POINT pt) {
    if (!app_) return;
    Box* b = app_->Config().Find(boxId);
    if (!b || index < 0 || index >= (int)b->icons.size()) return;

    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, 401, L"打开");
    AppendMenuW(menu, MF_STRING, 402, L"打开文件所在位置");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 403, L"从盒子取出，放回桌面");
    // 映射盒子里的图标就是原文件夹里的文件，右键改名容易误伤，这里只对普通盒子开放
    if (!b->IsMapped() && b->icons[index].find(L'\\') != std::wstring::npos)
        AppendMenuW(menu, MF_STRING, 405, L"重命名…");
    // 多选时给一批操作
    bool inSel = (app_->Config().selBox == boxId &&
                  std::find(app_->Config().selIdx.begin(), app_->Config().selIdx.end(), index) !=
                      app_->Config().selIdx.end());
    int selN = inSel ? (int)app_->Config().selIdx.size() : 0;
    if (selN > 1) {
        wchar_t m[64];
        swprintf_s(m, L"把选中的 %d 个一起放回桌面", selN);
        AppendMenuW(menu, MF_STRING, 404, m);
    }

    HWND host = app_->Host();
    if (host) SetForegroundWindow(host);
    int cmd = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN,
                                  pt.x, pt.y, 0, host, nullptr);
    if (host) PostMessageW(host, WM_NULL, 0, 0);
    DestroyMenu(menu);
    if (cmd == 0) return;

    if (cmd == 401) {
        app_->OpenIcon(boxId, index);
    } else if (cmd == 402) {
        app_->RevealIcon(boxId, index);
    } else if (cmd == 403) {
        app_->Config().ClearSelection();
        app_->ReleaseIcon(*b, index, POINT{-200000, -200000});
        app_->LayoutBox(*b, false);
        app_->Save();
        app_->IconArt().DropDesktopMap();
        app_->Icons().Refresh();
        app_->Canvas().Paint(true);
    } else if (cmd == 404) {
        // 选中的一批一起放回桌面
        std::vector<int> idxs = app_->Config().selIdx;
        std::sort(idxs.begin(), idxs.end());
        int n = 0;
        for (int k = (int)idxs.size() - 1; k >= 0; --k)
            if (app_->ReleaseIcon(*b, idxs[k], POINT{-200000, -200000})) ++n;
        app_->Config().ClearSelection();
        app_->LayoutBox(*b, false);
        app_->Save();
        app_->IconArt().DropDesktopMap();
        app_->Icons().Refresh();
        app_->Canvas().Paint(true);
        Log(L"批量放回桌面: %d 个", n);
    } else if (cmd == 405) {
        // 重命名：直接改磁盘上的文件名（盒子里的图标就是文件本身）
        std::wstring full = b->icons[index];
        std::wstring oldName = PathFindFileNameW(full.c_str());
        std::wstring name = oldName;
        if (!PromptRename(app_->Host(), name)) return;
        if (name.empty() || name == oldName) return;
        std::wstring dir = full.substr(0, full.find_last_of(L'\\'));
        std::wstring target = dir + L"\\" + name;
        if (GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES) {
            MessageBoxW(app_->Host(), L"这个名字已经存在，换一个吧。", L"重命名", MB_ICONWARNING);
            return;
        }
        if (!MoveFileExW(full.c_str(), target.c_str(), 0)) {
            Log(L"重命名失败: %ls err=%lu", full.c_str(), GetLastError());
            MessageBoxW(app_->Host(), L"重命名失败（文件可能被占用）。", L"重命名", MB_ICONERROR);
            return;
        }
        app_->IconArt().DropDesktopMap();
        app_->Config().ClearSelection();
        app_->RenameIconPath(boxId, index, target);
        Log(L"重命名: %ls -> %ls", oldName.c_str(), name.c_str());
    }
}

// ---------------------------------------------------------------- 重命名对话框
namespace {
struct RenameCtx {
    HWND hwnd = nullptr;
    HWND edit = nullptr;
    bool done = false;
    bool ok   = false;
    std::wstring text;
} g_rn;

LRESULT CALLBACK RenameProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
        HINSTANCE hi = cs->hInstance;
        g_rn.edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", g_rn.text.c_str(),
                                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                    12, 14, 276, 26, hwnd, (HMENU)1001, hi, nullptr);
        CreateWindowExW(0, L"BUTTON", L"确定", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                        150, 52, 66, 26, hwnd, (HMENU)IDOK, hi, nullptr);
        CreateWindowExW(0, L"BUTTON", L"取消", WS_CHILD | WS_VISIBLE,
                        222, 52, 66, 26, hwnd, (HMENU)IDCANCEL, hi, nullptr);
        SendMessageW(g_rn.edit, EM_SETSEL, 0, -1);
        SetFocus(g_rn.edit);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK) {
            wchar_t buf[256] = {0};
            GetWindowTextW(g_rn.edit, buf, 256);
            g_rn.text = buf;
            g_rn.ok   = true;
            g_rn.done = true;
            return 0;
        }
        if (LOWORD(wp) == IDCANCEL) { g_rn.done = true; return 0; }
        break;
    case WM_CLOSE:
        g_rn.done = true;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

bool Interaction::PromptRename(HWND owner, std::wstring& value) {
    static bool clsReady = false;
    HINSTANCE hi = GetModuleHandleW(nullptr);
    if (!clsReady) {
        WNDCLASSEXW wc = {0};
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = RenameProc;
        wc.hInstance     = hi;
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"DeskBoxRenameWnd";
        RegisterClassExW(&wc);
        clsReady = true;
    }

    g_rn.text = value;
    g_rn.done = false;
    g_rn.ok   = false;

    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_TOPMOST, L"DeskBoxRenameWnd",
                                L"重命名盒子", WS_POPUP | WS_CAPTION | WS_SYSMENU,
                                0, 0, 316, 124, owner, nullptr, hi, nullptr);
    if (!hwnd) return false;

    RECT r;
    GetWindowRect(hwnd, &r);
    int w = RectW(r), h = RectH(r);
    POINT cur;
    GetCursorPos(&cur);
    SetWindowPos(hwnd, HWND_TOPMOST, cur.x - w / 2, cur.y - h, w, h, SWP_SHOWWINDOW);

    MSG msg;
    while (!g_rn.done && GetMessageW(&msg, nullptr, 0, 0)) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) { g_rn.done = true; break; }
        if (IsDialogMessageW(hwnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    DestroyWindow(hwnd);

    if (g_rn.ok) { value = g_rn.text; return true; }
    return false;
}

// ---------------------------------------------------------------- 就地重命名
// 编辑框直接盖在盒子标题栏上：盒子贴着屏幕顶部时也不会弹出到屏幕外。
namespace {
struct InlineCtx {
    HWND    edit    = nullptr;
    bool    done    = false;
    bool    ok      = false;
    WNDPROC oldProc = nullptr;
} g_ic;

LRESULT CALLBACK InlineEditProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_KEYDOWN:
        if (wp == VK_RETURN) { g_ic.ok = true;  g_ic.done = true; return 0; }
        if (wp == VK_ESCAPE) { g_ic.ok = false; g_ic.done = true; return 0; }
        break;
    case WM_CHAR:
        if (wp == L'\r' || wp == L'\n' || wp == 27) return 0;
        break;
    case WM_KILLFOCUS:
        if (!g_ic.done) { g_ic.ok = true; g_ic.done = true; }
        break;
    }
    return CallWindowProcW(g_ic.oldProc, h, m, wp, lp);
}
} // namespace

void Interaction::InlineRename(int boxId) {
    if (!app_) return;
    Box* b = app_->Config().Find(boxId);
    if (!b) return;

    RECT hdr = b->HeaderRect();
    int  h = 24;
    int  w = max(100, min(RectW(b->rc) - 130, 520));
    int  x = hdr.left + 8;
    int  y = hdr.top + (kHeaderHeight - h) / 2;

    g_ic.done = false;
    g_ic.ok   = false;

    HWND edit = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"EDIT", b->name.c_str(),
        WS_POPUP | ES_AUTOHSCROLL | ES_LEFT,
        x, y, w, h, app_->Host(), nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!edit) { Log(L"就地重命名: 创建编辑框失败 err=%u", GetLastError()); return; }

    HFONT f = CreateFontW(-16, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                          OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                          DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    if (f) SendMessageW(edit, WM_SETFONT, (WPARAM)f, TRUE);
    SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(6, 6));
    SendMessageW(edit, EM_SETSEL, 0, -1);

    g_ic.edit    = edit;
    g_ic.oldProc = (WNDPROC)SetWindowLongPtrW(edit, GWLP_WNDPROC, (LONG_PTR)InlineEditProc);

    ShowWindow(edit, SW_SHOWNORMAL);
    SetWindowPos(edit, HWND_TOPMOST, x, y, w, h, SWP_SHOWWINDOW);

    // 抢前台，保证键盘输入进到编辑框
    {
        HWND  fg = GetForegroundWindow();
        DWORD t1 = GetCurrentThreadId();
        DWORD t2 = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
        if (t2 && t2 != t1) AttachThreadInput(t1, t2, TRUE);
        SetForegroundWindow(edit);
        SetFocus(edit);
        if (t2 && t2 != t1) AttachThreadInput(t1, t2, FALSE);
    }

    MSG msg;
    while (!g_ic.done && GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    wchar_t buf[256] = {0};
    GetWindowTextW(edit, buf, 256);
    bool ok = g_ic.ok;

    SetWindowLongPtrW(edit, GWLP_WNDPROC, (LONG_PTR)g_ic.oldProc);
    DestroyWindow(edit);
    g_ic.edit = nullptr;
    if (f) DeleteObject(f);

    if (ok && buf[0]) app_->RenameBox(boxId, buf);
    app_->Canvas().Paint(true);
}

// ---------------------------------------------------------------- 文字盒子（便签）编辑
namespace {
struct NoteCtx {
    HWND    edit    = nullptr;
    bool    done    = false;
    bool    ok      = false;
    WNDPROC oldProc = nullptr;
} g_nc;

LRESULT CALLBACK NoteEditProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_KEYDOWN:
        // 多行编辑里 Enter 要留给换行，保存用 Ctrl+Enter
        if (wp == VK_RETURN && (GetKeyState(VK_CONTROL) & 0x8000)) {
            g_nc.ok = true; g_nc.done = true; return 0;
        }
        if (wp == VK_ESCAPE) { g_nc.ok = false; g_nc.done = true; return 0; }
        break;
    case WM_CHAR:
        if (wp == 27) return 0;
        break;
    case WM_KILLFOCUS:
        if (!g_nc.done) { g_nc.ok = true; g_nc.done = true; }
        break;
    }
    return CallWindowProcW(g_nc.oldProc, h, m, wp, lp);
}
} // namespace

void Interaction::EditNote(int boxId) {
    if (!app_) return;
    Box* b = app_->Config().Find(boxId);
    if (!b || !b->IsText()) return;

    // 编辑框正好盖住盒子内容区，看起来就是直接在盒子里打字
    RECT cr = b->ContentRect(app_->Config().padding);
    int x = cr.left, y = cr.top;
    int w = max(120, RectW(cr)), h = max(60, RectH(cr));

    g_nc.done = false;
    g_nc.ok   = false;

    HWND edit = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"EDIT", b->note.c_str(),
        WS_POPUP | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL | WS_VSCROLL | ES_LEFT,
        x, y, w, h, app_->Host(), nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!edit) { Log(L"文字盒子编辑: 创建编辑框失败 err=%u", GetLastError()); return; }

    HFONT f = CreateFontW(-18, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                          OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                          DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    if (f) SendMessageW(edit, WM_SETFONT, (WPARAM)f, TRUE);
    SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(8, 8));
    SendMessageW(edit, EM_SETSEL, 0, -1);

    g_nc.edit    = edit;
    g_nc.oldProc = (WNDPROC)SetWindowLongPtrW(edit, GWLP_WNDPROC, (LONG_PTR)NoteEditProc);

    ShowWindow(edit, SW_SHOWNORMAL);
    SetWindowPos(edit, HWND_TOPMOST, x, y, w, h, SWP_SHOWWINDOW);

    {
        HWND  fg = GetForegroundWindow();
        DWORD t1 = GetCurrentThreadId();
        DWORD t2 = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
        if (t2 && t2 != t1) AttachThreadInput(t1, t2, TRUE);
        SetForegroundWindow(edit);
        SetFocus(edit);
        if (t2 && t2 != t1) AttachThreadInput(t1, t2, FALSE);
    }

    MSG msg;
    while (!g_nc.done && GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    int len = GetWindowTextLengthW(edit);
    std::wstring text;
    if (len > 0) {
        text.resize((size_t)len + 1);
        int got = GetWindowTextW(edit, &text[0], len + 1);
        text.resize(got > 0 ? (size_t)got : 0);
    }
    bool ok = g_nc.ok;

    SetWindowLongPtrW(edit, GWLP_WNDPROC, (LONG_PTR)g_nc.oldProc);
    DestroyWindow(edit);
    g_nc.edit = nullptr;
    if (f) DeleteObject(f);

    if (ok) {
        // 编辑框里的换行统一成 \n，免得存下来变成方块
        std::wstring clean;
        clean.reserve(text.size());
        for (wchar_t c : text) {
            if (c == L'\r') continue;
            clean.push_back(c);
        }
        b->note = clean;
        app_->SaveNote(boxId);
    }
    app_->Canvas().Paint(true);
}
