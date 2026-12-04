#include "app_window.h"

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <filesystem>
#include <vector>

#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>

#include <winrt/base.h>

namespace reader {

namespace {

constexpr wchar_t kFrameClassName[] = L"NativePdfViewerFrame";
constexpr wchar_t kViewportClassName[] = L"NativePdfViewerViewport";

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

enum CommandId : WORD {
    IDM_FILE_OPEN = 1001,
    IDM_FILE_CLOSE = 1002,
    IDM_FILE_EXIT = 1003,
    IDM_FILE_RECENT_BASE = 1100,
    IDM_FILE_RECENT_END = 1109,
    IDM_FILE_RECENT_CLEAR = 1199,
    IDM_FILE_RECENT_EMPTY = 1198,

    IDM_VIEW_ZOOM_IN = 2001,
    IDM_VIEW_ZOOM_OUT = 2002,
    IDM_VIEW_ZOOM_RESET = 2003,
    IDM_VIEW_FIT_WIDTH = 2004,
    IDM_VIEW_FIT_PAGE = 2005,
    IDM_VIEW_TOGGLE_DRAWER = 2006,

    IDC_DRAWER_LIST = 2101,
    IDC_DRAWER_EDIT = 2102,
    IDC_DRAWER_SAVE = 2103,
    IDC_DRAWER_DELETE = 2104,
    IDC_DRAWER_AGENT = 2105,

    IDM_NAV_FIRST = 3001,
    IDM_NAV_PREV = 3002,
    IDM_NAV_NEXT = 3003,
    IDM_NAV_LAST = 3004,

    IDM_MARK_HIGHLIGHT_YELLOW = 4001,
    IDM_MARK_HIGHLIGHT_GREEN = 4002,
    IDM_MARK_HIGHLIGHT_BLUE = 4003,
    IDM_MARK_HIGHLIGHT_PINK = 4004,
    IDM_MARK_UNDERLINE = 4005,
    IDM_MARK_BOX = 4006,
    IDM_MARK_CLEAR_SELECTION = 4007,
    IDM_MARK_DELETE = 4008,
    IDM_MARK_COPY_IMAGE = 4020,
    IDM_MARK_COPY_TEXT = 4021,
    IDM_MARK_SNAP_WORDS = 4022,
    IDM_MARK_UNDO = 4009,
    IDM_MARK_REDO = 4010,
    IDM_MARK_CLEAR_ALL = 4011,
    IDM_MARK_EDIT_COLOR_YELLOW = 4012,
    IDM_MARK_EDIT_COLOR_GREEN = 4013,
    IDM_MARK_EDIT_COLOR_BLUE = 4014,
    IDM_MARK_EDIT_COLOR_PINK = 4015,
    IDM_MARK_EDIT_COLOR_RED = 4016,
    IDM_MARK_EDIT_STYLE_HIGHLIGHT = 4017,
    IDM_MARK_EDIT_STYLE_UNDERLINE = 4018,
    IDM_MARK_EDIT_STYLE_BOX = 4019,
    IDM_MARK_JUMP_EMPTY = 4099,
    IDM_MARK_JUMP_BASE = 4100,
    IDM_MARK_JUMP_END = 4149
};

struct CoTaskMemDeleter {
    void operator()(void* p) const noexcept {
        if (p) {
            CoTaskMemFree(p);
        }
    }
};
template <typename T>
using UniqueCoTaskMem = std::unique_ptr<T, CoTaskMemDeleter>;

struct ScopedDropHandle {
    explicit ScopedDropHandle(HDROP drop) noexcept : hDrop(drop) {}
    ~ScopedDropHandle() {
        if (hDrop) {
            DragFinish(hDrop);
        }
    }
    ScopedDropHandle(const ScopedDropHandle&) = delete;
    ScopedDropHandle& operator=(const ScopedDropHandle&) = delete;
    HDROP hDrop = nullptr;
};

bool QuerySystemDarkTheme() noexcept {
    DWORD value = 1;
    DWORD size = sizeof(value);
    const LSTATUS status = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &value,
        &size);
    if (status == ERROR_SUCCESS) {
        return value == 0;
    }
    return false;
}

int ScaleDip(int dip, uint32_t dpi) noexcept {
    return MulDiv(dip, static_cast<int>(dpi), 96);
}

std::wstring EscapeMenuMnemonics(const std::wstring& text) {
    std::wstring escaped;
    escaped.reserve(text.size());
    for (wchar_t ch : text) {
        if (ch == L'&') {
            escaped += L"&&";
        } else {
            escaped += ch;
        }
    }
    return escaped;
}

} // namespace

bool AppWindow::Create(HINSTANCE instance, int showCmd, const std::wstring& initialFilePath) {
    m_instance = instance;

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_BAR_CLASSES;
    InitCommonControlsEx(&icc);

    WNDCLASSEXW frameWc{};
    frameWc.cbSize = sizeof(frameWc);
    frameWc.style = CS_HREDRAW | CS_VREDRAW;
    frameWc.lpfnWndProc = FrameWndProc;
    frameWc.hInstance = m_instance;
    frameWc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    frameWc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    frameWc.hbrBackground = nullptr;
    frameWc.lpszClassName = kFrameClassName;
    if (!RegisterClassExW(&frameWc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    WNDCLASSEXW viewWc{};
    viewWc.cbSize = sizeof(viewWc);
    viewWc.style = CS_DBLCLKS;
    viewWc.lpfnWndProc = ViewportWndProc;
    viewWc.hInstance = m_instance;
    viewWc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    viewWc.hbrBackground = nullptr;
    viewWc.lpszClassName = kViewportClassName;
    if (!RegisterClassExW(&viewWc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    CreateMenusAndAccelerators();

    m_frameHwnd = CreateWindowExW(
        WS_EX_APPWINDOW,
        kFrameClassName,
        L"PDF Viewer",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        1100,
        820,
        nullptr,
        m_menuBar.get(),
        m_instance,
        this);
    if (!m_frameHwnd) {
        return false;
    }
    // Frame window now owns the menu bar once attached.
    m_menuBar.release();

    m_dpi = GetDpiForWindow(m_frameHwnd);
    if (m_dpi == 0) {
        m_dpi = 96;
    }

    // Resize initial window to DPI-aware size if still default
    SetWindowPos(
        m_frameHwnd,
        nullptr,
        0,
        0,
        ScaleDip(1060, m_dpi),
        ScaleDip(780, m_dpi),
        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    m_statusHwnd = CreateWindowExW(
        0,
        STATUSCLASSNAMEW,
        nullptr,
        WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
        0,
        0,
        0,
        0,
        m_frameHwnd,
        nullptr,
        m_instance,
        nullptr);

    m_viewportHwnd = CreateWindowExW(
        0,
        kViewportClassName,
        nullptr,
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | WS_CLIPSIBLINGS,
        0,
        0,
        100,
        100,
        m_frameHwnd,
        nullptr,
        m_instance,
        this);
    if (!m_viewportHwnd) {
        return false;
    }

    CreateNotesDrawer();
    LayoutChildren();

    RECT viewRc{};
    GetClientRect(m_viewportHwnd, &viewRc);
    const uint32_t vw = static_cast<uint32_t>(std::max<LONG>(1, viewRc.right - viewRc.left));
    const uint32_t vh = static_cast<uint32_t>(std::max<LONG>(1, viewRc.bottom - viewRc.top));

    const HRESULT initHr = m_renderer.InitializeForWindow(m_viewportHwnd, vw, vh, m_dpi);
    if (FAILED(initHr)) {
        MessageBoxW(
            m_frameHwnd,
            L"Failed to initialize Direct3D/Direct2D rendering pipeline.",
            L"PDF Viewer",
            MB_OK | MB_ICONERROR);
        return false;
    }

    DragAcceptFiles(m_frameHwnd, TRUE);
    m_recentFiles.Load();
    UpdateRecentFilesMenu();
    UpdateMarksMenu();
    {
        const ZoomState savedZoom = m_stateStore.LoadZoomState();
        m_renderer.SetCustomZoom(savedZoom.customZoom);
        if (savedZoom.mode != ZoomMode::Custom) {
            m_renderer.SetZoomMode(savedZoom.mode);
        }
    }
    m_renderer.SetAnnotations(&m_annotations);
    UpdateThemeFromSystem();
    UpdateScrollBars();
    UpdateChrome();

    if (!initialFilePath.empty()) {
        OpenDocument(initialFilePath);
    } else {
        const std::wstring lastDoc = m_stateStore.LoadLastActiveDocument();
        if (!lastDoc.empty()) {
            const DWORD attrs = GetFileAttributesW(lastDoc.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                OpenDocument(lastDoc);
            } else {
                m_stateStore.SaveLastActiveDocument(L"");
            }
        }
    }

    ShowWindow(m_frameHwnd, showCmd);
    UpdateWindow(m_frameHwnd);
    SetFocus(m_viewportHwnd);
    return true;
}

void AppWindow::CreateMenusAndAccelerators() {
    UniqueMenu menuBar(CreateMenu());
    UniqueMenu fileMenu(CreatePopupMenu());
    UniqueMenu recentMenu(CreatePopupMenu());
    UniqueMenu editMenu(CreatePopupMenu());
    UniqueMenu viewMenu(CreatePopupMenu());
    UniqueMenu navMenu(CreatePopupMenu());
    UniqueMenu marksMenu(CreatePopupMenu());

    m_recentMenu = recentMenu.get();
    m_marksMenu = marksMenu.get();

    AppendMenuW(fileMenu.get(), MF_STRING, IDM_FILE_OPEN, L"&Open...\tCtrl+O");
    AppendMenuW(fileMenu.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(recentMenu.release()), L"Open &Recent");
    AppendMenuW(fileMenu.get(), MF_STRING, IDM_FILE_CLOSE, L"&Close\tCtrl+W");
    AppendMenuW(fileMenu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(fileMenu.get(), MF_STRING, IDM_FILE_EXIT, L"E&xit");

    AppendMenuW(editMenu.get(), MF_STRING, IDM_MARK_UNDO, L"&Undo Mark\tCtrl+Z");
    AppendMenuW(editMenu.get(), MF_STRING, IDM_MARK_REDO, L"&Redo Mark\tCtrl+Y");
    AppendMenuW(editMenu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(editMenu.get(), MF_STRING, IDM_MARK_COPY_IMAGE, L"Copy &Image\tCtrl+C");
    AppendMenuW(editMenu.get(), MF_STRING, IDM_MARK_COPY_TEXT, L"Copy &Text (OCR)\tCtrl+Shift+C");
    AppendMenuW(editMenu.get(), MF_STRING, IDM_MARK_DELETE, L"&Delete Selected Mark\tDel");
    AppendMenuW(editMenu.get(), MF_STRING, IDM_MARK_CLEAR_ALL, L"&Clear All Marks");

    AppendMenuW(viewMenu.get(), MF_STRING, IDM_VIEW_ZOOM_IN, L"Zoom &In\tCtrl++");
    AppendMenuW(viewMenu.get(), MF_STRING, IDM_VIEW_ZOOM_OUT, L"Zoom &Out\tCtrl+-");
    AppendMenuW(viewMenu.get(), MF_STRING, IDM_VIEW_ZOOM_RESET, L"&Actual Size (100%)\tCtrl+0");
    AppendMenuW(viewMenu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(viewMenu.get(), MF_STRING, IDM_VIEW_FIT_WIDTH, L"Fit to &Width\tCtrl+1");
    AppendMenuW(viewMenu.get(), MF_STRING, IDM_VIEW_FIT_PAGE, L"Fit to &Page\tCtrl+2");
    AppendMenuW(viewMenu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(viewMenu.get(), MF_STRING, IDM_VIEW_TOGGLE_DRAWER, L"&Notes & Comments Drawer\tCtrl+Shift+N");

    AppendMenuW(navMenu.get(), MF_STRING, IDM_NAV_FIRST, L"&First Page\tHome");
    AppendMenuW(navMenu.get(), MF_STRING, IDM_NAV_PREV, L"&Previous Page\tPage Up");
    AppendMenuW(navMenu.get(), MF_STRING, IDM_NAV_NEXT, L"&Next Page\tPage Down");
    AppendMenuW(navMenu.get(), MF_STRING, IDM_NAV_LAST, L"&Last Page\tEnd");

    AppendMenuW(menuBar.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(fileMenu.release()), L"&File");
    AppendMenuW(menuBar.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(editMenu.release()), L"&Edit");
    AppendMenuW(menuBar.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(viewMenu.release()), L"&View");
    AppendMenuW(menuBar.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(navMenu.release()), L"&Navigate");
    AppendMenuW(menuBar.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(marksMenu.release()), L"&Marks");

    m_menuBar = std::move(menuBar);

    static constexpr ACCEL accels[] = {
        { FVIRTKEY | FCONTROL, 'O', IDM_FILE_OPEN },
        { FVIRTKEY | FCONTROL, 'W', IDM_FILE_CLOSE },
        { FVIRTKEY | FCONTROL, 'C', IDM_MARK_COPY_IMAGE },
        { FVIRTKEY | FCONTROL | FSHIFT, 'C', IDM_MARK_COPY_TEXT },
        { FVIRTKEY | FCONTROL | FSHIFT, 'N', IDM_VIEW_TOGGLE_DRAWER },
        { FVIRTKEY | FCONTROL, 'Z', IDM_MARK_UNDO },
        { FVIRTKEY | FCONTROL, 'Y', IDM_MARK_REDO },
        { FVIRTKEY | FCONTROL, VK_OEM_PLUS, IDM_VIEW_ZOOM_IN },
        { FVIRTKEY | FCONTROL, VK_ADD, IDM_VIEW_ZOOM_IN },
        { FVIRTKEY | FCONTROL, VK_OEM_MINUS, IDM_VIEW_ZOOM_OUT },
        { FVIRTKEY | FCONTROL, VK_SUBTRACT, IDM_VIEW_ZOOM_OUT },
        { FVIRTKEY | FCONTROL, '0', IDM_VIEW_ZOOM_RESET },
        { FVIRTKEY | FCONTROL, VK_NUMPAD0, IDM_VIEW_ZOOM_RESET },
        { FVIRTKEY | FCONTROL, '1', IDM_VIEW_FIT_WIDTH },
        { FVIRTKEY | FCONTROL, VK_NUMPAD1, IDM_VIEW_FIT_WIDTH },
        { FVIRTKEY | FCONTROL, '2', IDM_VIEW_FIT_PAGE },
        { FVIRTKEY | FCONTROL, VK_NUMPAD2, IDM_VIEW_FIT_PAGE }
    };
    m_accel.reset(CreateAcceleratorTableW(const_cast<ACCEL*>(accels), static_cast<int>(std::size(accels))));
}

void AppWindow::UpdateRecentFilesMenu() {
    if (!m_recentMenu) {
        return;
    }

    while (GetMenuItemCount(m_recentMenu) > 0) {
        DeleteMenu(m_recentMenu, 0, MF_BYPOSITION);
    }

    const auto& items = m_recentFiles.Items();
    if (items.empty()) {
        AppendMenuW(m_recentMenu, MF_STRING | MF_GRAYED, IDM_FILE_RECENT_EMPTY, L"(Empty)");
        return;
    }

    const size_t count = std::min<size_t>(items.size(), IDM_FILE_RECENT_END - IDM_FILE_RECENT_BASE + 1);
    for (size_t i = 0; i < count; ++i) {
        const std::filesystem::path p(items[i]);
        const std::wstring name = p.filename().wstring();
        const std::wstring label = L"&" + std::to_wstring(i + 1) + L" " +
                                   EscapeMenuMnemonics(name.empty() ? items[i] : name);
        AppendMenuW(
            m_recentMenu,
            MF_STRING,
            static_cast<UINT_PTR>(IDM_FILE_RECENT_BASE + i),
            label.c_str());
    }

    AppendMenuW(m_recentMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m_recentMenu, MF_STRING, IDM_FILE_RECENT_CLEAR, L"&Clear Recent Files");
}

void AppWindow::UpdateMarksMenu() {
    if (!m_marksMenu) {
        return;
    }

    while (GetMenuItemCount(m_marksMenu) > 0) {
        DeleteMenu(m_marksMenu, 0, MF_BYPOSITION);
    }

    const auto& marks = m_annotations.Marks();
    if (!m_document.IsOpen() || marks.empty()) {
        AppendMenuW(m_marksMenu, MF_STRING | MF_GRAYED, IDM_MARK_JUMP_EMPTY, L"(No Marks)");
        return;
    }

    const size_t maxItems = static_cast<size_t>(IDM_MARK_JUMP_END - IDM_MARK_JUMP_BASE + 1);
    const size_t count = std::min(marks.size(), maxItems);
    for (size_t i = 0; i < count; ++i) {
        const auto& m = marks[i];
        const wchar_t* styleName = L"Highlight";
        if (m.style == MarkStyle::Underline) {
            styleName = L"Underline";
        } else if (m.style == MarkStyle::Box) {
            styleName = L"Box";
        }
        wchar_t label[128]{};
        swprintf_s(
            label,
            L"Page %u \u2014 %s (#%llu)",
            m.pageIndex + 1,
            styleName,
            static_cast<unsigned long long>(m.id));
        const UINT flags = MF_STRING |
            ((m_selectedMarkId && *m_selectedMarkId == m.id) ? MF_CHECKED : MF_UNCHECKED);
        AppendMenuW(
            m_marksMenu,
            flags,
            static_cast<UINT_PTR>(IDM_MARK_JUMP_BASE + i),
            label);
    }
    UpdateNotesDrawer();
}

void AppWindow::CreateNotesDrawer() {
    static constexpr wchar_t kDrawerClass[] = L"NativePdfViewerNotesDrawer";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) -> LRESULT {
        if (msg == WM_COMMAND) {
            if (HWND parent = GetParent(hwnd)) {
                return SendMessageW(parent, msg, wParam, lParam);
            }
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    };
    wc.hInstance = m_instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kDrawerClass;
    RegisterClassExW(&wc);

    m_drawerHwnd = CreateWindowExW(
        0,
        kDrawerClass,
        nullptr,
        WS_CHILD | WS_CLIPSIBLINGS | WS_BORDER,
        0,
        0,
        300,
        400,
        m_frameHwnd,
        nullptr,
        m_instance,
        nullptr);
    if (!m_drawerHwnd) {
        return;
    }

    m_drawerListHwnd = CreateWindowExW(
        WS_EX_CLIENTEDGE,
        L"LISTBOX",
        nullptr,
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
        0, 0, 100, 100,
        m_drawerHwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_DRAWER_LIST)),
        m_instance,
        nullptr);

    m_drawerEditHwnd = CreateWindowExW(
        WS_EX_CLIENTEDGE,
        L"EDIT",
        nullptr,
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_LEFT | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN,
        0, 0, 100, 100,
        m_drawerHwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_DRAWER_EDIT)),
        m_instance,
        nullptr);

    m_drawerSaveBtnHwnd = CreateWindowExW(
        0,
        L"BUTTON",
        L"Save Note",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        0, 0, 80, 26,
        m_drawerHwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_DRAWER_SAVE)),
        m_instance,
        nullptr);

    m_drawerDeleteBtnHwnd = CreateWindowExW(
        0,
        L"BUTTON",
        L"Delete",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        0, 0, 70, 26,
        m_drawerHwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_DRAWER_DELETE)),
        m_instance,
        nullptr);

    m_drawerAgentBtnHwnd = CreateWindowExW(
        0,
        L"BUTTON",
        L"Ask Agent (Soon)",
        WS_CHILD | WS_VISIBLE | WS_DISABLED | BS_PUSHBUTTON,
        0, 0, 110, 26,
        m_drawerHwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_DRAWER_AGENT)),
        m_instance,
        nullptr);
}

void AppWindow::UpdateNotesDrawer() {
    if (!m_drawerListHwnd || !m_drawerEditHwnd) {
        return;
    }

    m_updatingDrawer = true;
    SendMessageW(m_drawerListHwnd, LB_RESETCONTENT, 0, 0);

    const auto& marks = m_annotations.Marks();
    int selectedIdx = LB_ERR;
    for (size_t i = 0; i < marks.size(); ++i) {
        const auto& m = marks[i];
        const wchar_t* styleName = L"Highlight";
        if (m.style == MarkStyle::Underline) styleName = L"Underline";
        else if (m.style == MarkStyle::Box) styleName = L"Box";

        std::wstring preview = m.note;
        for (wchar_t& ch : preview) {
            if (ch == L'\r' || ch == L'\n' || ch == L'\t') {
                ch = L' ';
            }
        }
        if (preview.size() > 42) {
            preview = preview.substr(0, 39) + L"...";
        }

        std::wstring row = L"P" + std::to_wstring(m.pageIndex + 1) + L" | " + styleName;
        if (!preview.empty()) {
            row += L" - " + preview;
        }

        const LRESULT idx = SendMessageW(m_drawerListHwnd, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(row.c_str()));
        if (idx >= 0) {
            SendMessageW(m_drawerListHwnd, LB_SETITEMDATA, static_cast<WPARAM>(idx), static_cast<LPARAM>(m.id));
            if (m_selectedMarkId && *m_selectedMarkId == m.id) {
                selectedIdx = static_cast<int>(idx);
            }
        }
    }

    if (selectedIdx != LB_ERR) {
        SendMessageW(m_drawerListHwnd, LB_SETCURSEL, static_cast<WPARAM>(selectedIdx), 0);
        const PageMark* selMark = m_annotations.FindMark(*m_selectedMarkId);
        SetWindowTextW(m_drawerEditHwnd, selMark ? selMark->note.c_str() : L"");
        EnableWindow(m_drawerEditHwnd, TRUE);
        EnableWindow(m_drawerSaveBtnHwnd, TRUE);
        EnableWindow(m_drawerDeleteBtnHwnd, TRUE);
    } else {
        SetWindowTextW(m_drawerEditHwnd, L"");
        EnableWindow(m_drawerEditHwnd, FALSE);
        EnableWindow(m_drawerSaveBtnHwnd, FALSE);
        EnableWindow(m_drawerDeleteBtnHwnd, FALSE);
    }

    m_updatingDrawer = false;
}

void AppWindow::ToggleNotesDrawer() {
    m_drawerOpen = !m_drawerOpen;
    if (m_drawerHwnd) {
        ShowWindow(m_drawerHwnd, m_drawerOpen ? SW_SHOW : SW_HIDE);
    }
    LayoutChildren();
    UpdateNotesDrawer();
    UpdateChrome();
    InvalidateViewport();
}

void AppWindow::LayoutChildren() {
    if (!m_frameHwnd) {
        return;
    }

    RECT clientRc{};
    GetClientRect(m_frameHwnd, &clientRc);
    const int clientW = std::max<int>(1, clientRc.right - clientRc.left);
    const int clientH = std::max<int>(1, clientRc.bottom - clientRc.top);

    int statusH = 0;
    if (m_statusHwnd) {
        SendMessageW(m_statusHwnd, WM_SIZE, 0, 0);
        RECT statusRc{};
        GetWindowRect(m_statusHwnd, &statusRc);
        statusH = std::max<int>(0, statusRc.bottom - statusRc.top);

        const int parts[3] = {
            std::max(120, clientW - ScaleDip(320, m_dpi)),
            std::max(200, clientW - ScaleDip(190, m_dpi)),
            -1
        };
        SendMessageW(m_statusHwnd, SB_SETPARTS, 3, reinterpret_cast<LPARAM>(parts));
    }

    const int drawerW = (m_drawerOpen && m_drawerHwnd) ? std::min(ScaleDip(300, m_dpi), std::max(180, clientW / 2)) : 0;
    const int viewW = std::max<int>(1, clientW - drawerW);
    const int viewH = std::max<int>(1, clientH - statusH);

    if (m_viewportHwnd) {
        SetWindowPos(
            m_viewportHwnd,
            nullptr,
            0,
            0,
            viewW,
            viewH,
            SWP_NOZORDER | SWP_NOACTIVATE);
    }

    if (m_drawerHwnd && m_drawerOpen) {
        SetWindowPos(
            m_drawerHwnd,
            nullptr,
            viewW,
            0,
            drawerW,
            viewH,
            SWP_NOZORDER | SWP_NOACTIVATE);

        const int pad = ScaleDip(8, m_dpi);
        const int btnH = ScaleDip(26, m_dpi);
        const int editH = ScaleDip(110, m_dpi);
        const int innerW = std::max(40, drawerW - 2 * pad);
        const int listH = std::max(60, viewH - editH - btnH - 4 * pad);

        if (m_drawerListHwnd) {
            SetWindowPos(m_drawerListHwnd, nullptr, pad, pad, innerW, listH, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        const int editY = pad + listH + pad;
        if (m_drawerEditHwnd) {
            SetWindowPos(m_drawerEditHwnd, nullptr, pad, editY, innerW, editH, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        const int btnY = editY + editH + pad;
        const int saveW = ScaleDip(80, m_dpi);
        const int delW = ScaleDip(62, m_dpi);
        const int agentW = std::max(60, innerW - saveW - delW - 2 * ScaleDip(4, m_dpi));
        if (m_drawerSaveBtnHwnd) {
            SetWindowPos(m_drawerSaveBtnHwnd, nullptr, pad, btnY, saveW, btnH, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (m_drawerDeleteBtnHwnd) {
            SetWindowPos(m_drawerDeleteBtnHwnd, nullptr, pad + saveW + ScaleDip(4, m_dpi), btnY, delW, btnH, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (m_drawerAgentBtnHwnd) {
            SetWindowPos(m_drawerAgentBtnHwnd, nullptr, pad + saveW + delW + 2 * ScaleDip(4, m_dpi), btnY, agentW, btnH, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
}

void AppWindow::UpdateThemeFromSystem() {
    const bool dark = QuerySystemDarkTheme();
    m_renderer.SetDarkTheme(dark);

    if (m_frameHwnd) {
        const BOOL darkVal = dark ? TRUE : FALSE;
        DwmSetWindowAttribute(m_frameHwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &darkVal, sizeof(darkVal));
    }
    InvalidateViewport();
}

void AppWindow::UpdateScrollBars() {
    if (!m_viewportHwnd) {
        return;
    }
    m_updatingScrollBars = true;

    const ScrollMetrics m = m_renderer.GetScrollMetrics();

    SCROLLINFO siV{};
    siV.cbSize = sizeof(siV);
    siV.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    siV.nMin = 0;
    siV.nMax = std::max(0, static_cast<int>(std::ceil(m.contentHeightPx)) - 1);
    siV.nPage = std::max(1u, static_cast<UINT>(std::floor(m.viewportHeightPx)));
    siV.nPos = static_cast<int>(std::round(m.scrollY));
    SetScrollInfo(m_viewportHwnd, SB_VERT, &siV, TRUE);

    SCROLLINFO siH{};
    siH.cbSize = sizeof(siH);
    siH.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    siH.nMin = 0;
    siH.nMax = std::max(0, static_cast<int>(std::ceil(m.contentWidthPx)) - 1);
    siH.nPage = std::max(1u, static_cast<UINT>(std::floor(m.viewportWidthPx)));
    siH.nPos = static_cast<int>(std::round(m.scrollX));
    SetScrollInfo(m_viewportHwnd, SB_HORZ, &siH, TRUE);

    m_updatingScrollBars = false;
}

void AppWindow::UpdateChrome() {
    const bool hasDoc = m_document.IsOpen();
    const uint32_t pageCount = m_document.PageCount();
    const uint32_t curPage = hasDoc ? (m_renderer.CurrentPageIndex() + 1) : 0;
    const int zoomPct = static_cast<int>(std::round(m_renderer.EffectiveZoom() * 100.0f));

    if (m_frameHwnd) {
        if (hasDoc) {
            wchar_t title[512]{};
            swprintf_s(
                title,
                L"%s \u2014 Page %u / %u (%d%%)",
                m_document.FileName().c_str(),
                curPage,
                pageCount,
                zoomPct);
            SetWindowTextW(m_frameHwnd, title);
        } else {
            SetWindowTextW(m_frameHwnd, L"PDF Viewer");
        }

        if (HMENU menu = GetMenu(m_frameHwnd)) {
            const UINT docState = hasDoc ? MF_ENABLED : MF_GRAYED;
            EnableMenuItem(menu, IDM_FILE_CLOSE, MF_BYCOMMAND | docState);
            EnableMenuItem(menu, IDM_VIEW_ZOOM_IN, MF_BYCOMMAND | docState);
            EnableMenuItem(menu, IDM_VIEW_ZOOM_OUT, MF_BYCOMMAND | docState);
            EnableMenuItem(menu, IDM_VIEW_ZOOM_RESET, MF_BYCOMMAND | docState);
            EnableMenuItem(menu, IDM_VIEW_FIT_WIDTH, MF_BYCOMMAND | docState);
            EnableMenuItem(menu, IDM_VIEW_FIT_PAGE, MF_BYCOMMAND | docState);
            EnableMenuItem(menu, IDM_NAV_FIRST, MF_BYCOMMAND | docState);
            EnableMenuItem(menu, IDM_NAV_PREV, MF_BYCOMMAND | docState);
            EnableMenuItem(menu, IDM_NAV_NEXT, MF_BYCOMMAND | docState);
            EnableMenuItem(menu, IDM_NAV_LAST, MF_BYCOMMAND | docState);
            EnableMenuItem(menu, IDM_MARK_UNDO, MF_BYCOMMAND | ((hasDoc && m_annotations.CanUndo()) ? MF_ENABLED : MF_GRAYED));
            EnableMenuItem(menu, IDM_MARK_REDO, MF_BYCOMMAND | ((hasDoc && m_annotations.CanRedo()) ? MF_ENABLED : MF_GRAYED));
            const bool hasCopyTarget = hasDoc && (m_renderer.GetActiveSelection().hasSelection || m_selectedMarkId.has_value());
            EnableMenuItem(menu, IDM_MARK_COPY_IMAGE, MF_BYCOMMAND | (hasCopyTarget ? MF_ENABLED : MF_GRAYED));
            EnableMenuItem(menu, IDM_MARK_COPY_TEXT, MF_BYCOMMAND | (hasCopyTarget ? MF_ENABLED : MF_GRAYED));
            EnableMenuItem(menu, IDM_MARK_DELETE, MF_BYCOMMAND | ((hasDoc && m_selectedMarkId.has_value()) ? MF_ENABLED : MF_GRAYED));
            EnableMenuItem(menu, IDM_MARK_CLEAR_ALL, MF_BYCOMMAND | ((hasDoc && !m_annotations.Marks().empty()) ? MF_ENABLED : MF_GRAYED));

            const ZoomMode zm = m_renderer.GetZoomMode();
            CheckMenuItem(menu, IDM_VIEW_FIT_WIDTH, MF_BYCOMMAND | (zm == ZoomMode::FitWidth ? MF_CHECKED : MF_UNCHECKED));
            CheckMenuItem(menu, IDM_VIEW_FIT_PAGE, MF_BYCOMMAND | (zm == ZoomMode::FitPage ? MF_CHECKED : MF_UNCHECKED));
            CheckMenuItem(menu, IDM_VIEW_ZOOM_RESET, MF_BYCOMMAND | (zm == ZoomMode::Custom && zoomPct == 100 ? MF_CHECKED : MF_UNCHECKED));
            CheckMenuItem(menu, IDM_VIEW_TOGGLE_DRAWER, MF_BYCOMMAND | (m_drawerOpen ? MF_CHECKED : MF_UNCHECKED));
        }
    }

    if (m_statusHwnd) {
        if (hasDoc) {
            SendMessageW(m_statusHwnd, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(m_document.FilePath().c_str()));

            wchar_t pageBuf[64]{};
            swprintf_s(pageBuf, L"Page %u / %u", curPage, pageCount);
            SendMessageW(m_statusHwnd, SB_SETTEXTW, 1, reinterpret_cast<LPARAM>(pageBuf));

            const wchar_t* modeStr = L"";
            if (m_renderer.GetZoomMode() == ZoomMode::FitWidth) {
                modeStr = L" (Fit Width)";
            } else if (m_renderer.GetZoomMode() == ZoomMode::FitPage) {
                modeStr = L" (Fit Page)";
            }

            wchar_t zoomBuf[96]{};
            swprintf_s(zoomBuf, L"%d%%%s | %u DPI", zoomPct, modeStr, m_dpi);
            SendMessageW(m_statusHwnd, SB_SETTEXTW, 2, reinterpret_cast<LPARAM>(zoomBuf));
        } else {
            SendMessageW(m_statusHwnd, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(L"Ready \u2014 Drop a PDF or press Ctrl+O"));
            SendMessageW(m_statusHwnd, SB_SETTEXTW, 1, reinterpret_cast<LPARAM>(L"No document"));

            wchar_t dpiBuf[48]{};
            swprintf_s(dpiBuf, L"%u DPI", m_dpi);
            SendMessageW(m_statusHwnd, SB_SETTEXTW, 2, reinterpret_cast<LPARAM>(dpiBuf));
        }
    }
}

void AppWindow::InvalidateViewport() noexcept {
    if (m_viewportHwnd) {
        InvalidateRect(m_viewportHwnd, nullptr, FALSE);
    }
}

void AppWindow::SaveZoomPreference() const {
    m_stateStore.SaveZoomState(ZoomState{ m_renderer.GetZoomMode(), m_renderer.CustomZoom() });
}

void AppWindow::SaveCurrentDocumentPosition() const {
    if (!m_document.IsOpen()) {
        return;
    }
    const ScrollMetrics m = m_renderer.GetScrollMetrics();
    m_stateStore.SaveDocumentState(
        m_document.FilePath(),
        DocumentScrollState{
            m_renderer.CurrentPageIndex(),
            m.scrollX,
            m.scrollY
        });
}

void AppWindow::SaveAnnotationsForCurrentDocument() const {
    if (m_document.IsOpen()) {
        m_annotations.SaveForDocument(m_document.FilePath());
    }
}

bool AppWindow::OpenDocument(const std::wstring& filePath) {
    PdfDocumentWrapper nextDoc;
    const PdfLoadResult res = nextDoc.Open(filePath);
    if (!res.ok) {
        MessageBoxW(
            m_frameHwnd,
            res.errorMessage.c_str(),
            L"Unable to Open PDF",
            MB_OK | MB_ICONWARNING);
        return false;
    }

    SaveCurrentDocumentPosition();
    SaveAnnotationsForCurrentDocument();
    m_renderer.ClearDocument();
    m_annotations.Clear();
    m_selectedMarkId.reset();
    m_isDraggingSelection = false;
    m_document = std::move(nextDoc);
    m_recentFiles.Add(m_document.FilePath());
    m_stateStore.SaveLastActiveDocument(m_document.FilePath());
    m_annotations.LoadForDocument(m_document.FilePath());
    UpdateRecentFilesMenu();
    UpdateMarksMenu();
    m_renderer.SetDocument(&m_document);

    if (const auto savedPos = m_stateStore.LoadDocumentState(m_document.FilePath())) {
        m_renderer.SetScrollPosition(savedPos->scrollX, savedPos->scrollY);
        if (savedPos->scrollY <= 0.0f && savedPos->pageIndex > 0) {
            m_renderer.ScrollToPage(savedPos->pageIndex);
        }
    }

    UpdateScrollBars();
    UpdateChrome();
    InvalidateViewport();
    return true;
}

void AppWindow::CloseDocument() {
    SaveCurrentDocumentPosition();
    SaveAnnotationsForCurrentDocument();
    m_stateStore.SaveLastActiveDocument(L"");
    m_renderer.ClearDocument();
    m_annotations.Clear();
    m_selectedMarkId.reset();
    m_isDraggingSelection = false;
    m_document.Close();
    UpdateMarksMenu();
    UpdateScrollBars();
    UpdateChrome();
    InvalidateViewport();
}

void AppWindow::ShowOpenFileDialog() {
    winrt::com_ptr<IFileOpenDialog> dialog;
    HRESULT hr = CoCreateInstance(
        CLSID_FileOpenDialog,
        nullptr,
        CLSCTX_INPROC_SERVER,
        __uuidof(IFileOpenDialog),
        dialog.put_void());
    if (FAILED(hr) || !dialog) {
        return;
    }

    static constexpr COMDLG_FILTERSPEC filters[] = {
        { L"PDF Documents (*.pdf)", L"*.pdf" },
        { L"All Files (*.*)", L"*.*" }
    };
    dialog->SetFileTypes(static_cast<UINT>(std::size(filters)), filters);
    dialog->SetDefaultExtension(L"pdf");

    hr = dialog->Show(m_frameHwnd);
    if (FAILED(hr)) {
        return;
    }

    winrt::com_ptr<IShellItem> item;
    hr = dialog->GetResult(item.put());
    if (FAILED(hr) || !item) {
        return;
    }

    PWSTR rawPath = nullptr;
    hr = item->GetDisplayName(SIGDN_FILESYSPATH, &rawPath);
    if (SUCCEEDED(hr) && rawPath) {
        UniqueCoTaskMem<wchar_t> pathGuard(rawPath);
        OpenDocument(pathGuard.get());
    }
}

void AppWindow::HandleCommand(WORD commandId) {
    if (commandId >= IDM_FILE_RECENT_BASE && commandId <= IDM_FILE_RECENT_END) {
        const size_t idx = static_cast<size_t>(commandId - IDM_FILE_RECENT_BASE);
        const auto& items = m_recentFiles.Items();
        if (idx < items.size()) {
            const std::wstring path = items[idx];
            OpenDocument(path);
        }
        return;
    }

    if (commandId >= IDM_MARK_JUMP_BASE && commandId <= IDM_MARK_JUMP_END) {
        const size_t idx = static_cast<size_t>(commandId - IDM_MARK_JUMP_BASE);
        const auto& marks = m_annotations.Marks();
        if (idx < marks.size() && m_document.IsOpen()) {
            const auto& m = marks[idx];
            m_selectedMarkId = m.id;
            m_renderer.SetSelectedMarkId(m.id);
            m_renderer.ScrollToPage(m.pageIndex);
            UpdateMarksMenu();
            UpdateScrollBars();
            UpdateChrome();
            InvalidateViewport();
        }
        return;
    }

    switch (commandId) {
    case IDM_FILE_OPEN:
        ShowOpenFileDialog();
        break;
    case IDM_FILE_RECENT_CLEAR:
        m_recentFiles.Clear();
        UpdateRecentFilesMenu();
        break;
    case IDM_FILE_CLOSE:
        if (m_document.IsOpen()) {
            CloseDocument();
        } else {
            PostMessageW(m_frameHwnd, WM_CLOSE, 0, 0);
        }
        break;
    case IDM_FILE_EXIT:
        PostMessageW(m_frameHwnd, WM_CLOSE, 0, 0);
        break;
    case IDM_VIEW_ZOOM_IN:
        if (m_document.IsOpen()) {
            m_renderer.ZoomIn();
            SaveZoomPreference();
            UpdateScrollBars();
            UpdateChrome();
            InvalidateViewport();
        }
        break;
    case IDM_VIEW_ZOOM_OUT:
        if (m_document.IsOpen()) {
            m_renderer.ZoomOut();
            SaveZoomPreference();
            UpdateScrollBars();
            UpdateChrome();
            InvalidateViewport();
        }
        break;
    case IDM_VIEW_ZOOM_RESET:
        if (m_document.IsOpen()) {
            m_renderer.ResetZoom();
            SaveZoomPreference();
            UpdateScrollBars();
            UpdateChrome();
            InvalidateViewport();
        }
        break;
    case IDM_VIEW_FIT_WIDTH:
        m_renderer.SetZoomMode(ZoomMode::FitWidth);
        SaveZoomPreference();
        UpdateScrollBars();
        UpdateChrome();
        InvalidateViewport();
        break;
    case IDM_VIEW_FIT_PAGE:
        m_renderer.SetZoomMode(ZoomMode::FitPage);
        SaveZoomPreference();
        UpdateScrollBars();
        UpdateChrome();
        InvalidateViewport();
        break;
    case IDM_VIEW_TOGGLE_DRAWER:
        ToggleNotesDrawer();
        break;
    case IDC_DRAWER_LIST:
        if (!m_updatingDrawer && m_drawerListHwnd) {
            const LRESULT selIdx = SendMessageW(m_drawerListHwnd, LB_GETCURSEL, 0, 0);
            if (selIdx != LB_ERR) {
                const uint64_t markId = static_cast<uint64_t>(
                    SendMessageW(m_drawerListHwnd, LB_GETITEMDATA, static_cast<WPARAM>(selIdx), 0));
                if (const PageMark* m = m_annotations.FindMark(markId)) {
                    m_selectedMarkId = m->id;
                    m_renderer.SetSelectedMarkId(m->id);
                    m_renderer.ClearActiveSelection();
                    m_renderer.ScrollToPage(m->pageIndex);
                    UpdateNotesDrawer();
                    UpdateScrollBars();
                    UpdateChrome();
                    InvalidateViewport();
                }
            }
        }
        break;
    case IDC_DRAWER_SAVE:
        if (m_selectedMarkId && m_drawerEditHwnd) {
            const int len = GetWindowTextLengthW(m_drawerEditHwnd);
            std::wstring buf(static_cast<size_t>(std::max(0, len)) + 1, L'\0');
            if (len > 0) {
                GetWindowTextW(m_drawerEditHwnd, buf.data(), len + 1);
            }
            buf.resize(static_cast<size_t>(std::max(0, len)));
            m_annotations.UpdateMarkNote(*m_selectedMarkId, buf);
            SaveAnnotationsForCurrentDocument();
            UpdateMarksMenu();
            UpdateChrome();
            InvalidateViewport();
        }
        break;
    case IDC_DRAWER_DELETE:
        HandleCommand(IDM_MARK_DELETE);
        break;
    case IDM_NAV_FIRST:
        if (m_document.IsOpen()) {
            m_renderer.ScrollToPage(0);
            UpdateScrollBars();
            UpdateChrome();
            InvalidateViewport();
        }
        break;
    case IDM_NAV_PREV:
        if (m_document.IsOpen()) {
            const uint32_t cur = m_renderer.CurrentPageIndex();
            m_renderer.ScrollToPage(cur > 0 ? cur - 1 : 0);
            UpdateScrollBars();
            UpdateChrome();
            InvalidateViewport();
        }
        break;
    case IDM_NAV_NEXT:
        if (m_document.IsOpen()) {
            const uint32_t cur = m_renderer.CurrentPageIndex();
            const uint32_t last = m_document.PageCount() > 0 ? m_document.PageCount() - 1 : 0;
            m_renderer.ScrollToPage(std::min(cur + 1, last));
            UpdateScrollBars();
            UpdateChrome();
            InvalidateViewport();
        }
        break;
    case IDM_NAV_LAST:
        if (m_document.IsOpen()) {
            const uint32_t last = m_document.PageCount() > 0 ? m_document.PageCount() - 1 : 0;
            m_renderer.ScrollToPage(last);
            UpdateScrollBars();
            UpdateChrome();
            InvalidateViewport();
        }
        break;
    case IDM_MARK_HIGHLIGHT_YELLOW:
        ApplyMarkToActiveSelection(MarkStyle::Highlight, MarkColor{ 255, 235, 59 });
        break;
    case IDM_MARK_HIGHLIGHT_GREEN:
        ApplyMarkToActiveSelection(MarkStyle::Highlight, MarkColor{ 102, 187, 106 });
        break;
    case IDM_MARK_HIGHLIGHT_BLUE:
        ApplyMarkToActiveSelection(MarkStyle::Highlight, MarkColor{ 66, 165, 245 });
        break;
    case IDM_MARK_HIGHLIGHT_PINK:
        ApplyMarkToActiveSelection(MarkStyle::Highlight, MarkColor{ 236, 64, 122 });
        break;
    case IDM_MARK_UNDERLINE:
        ApplyMarkToActiveSelection(MarkStyle::Underline, MarkColor{ 229, 57, 53 });
        break;
    case IDM_MARK_BOX:
        ApplyMarkToActiveSelection(MarkStyle::Box, MarkColor{ 30, 136, 229 });
        break;
    case IDM_MARK_CLEAR_SELECTION:
        m_renderer.ClearActiveSelection();
        UpdateChrome();
        InvalidateViewport();
        break;
    case IDM_MARK_COPY_IMAGE:
        CopySelectedRegionToClipboard();
        break;
    case IDM_MARK_COPY_TEXT:
        CopySelectedTextViaOcr();
        break;
    case IDM_MARK_SNAP_WORDS:
        SnapSelectionToWordsViaOcr();
        break;
    case IDM_MARK_DELETE:
        if (m_selectedMarkId && m_annotations.RemoveMark(*m_selectedMarkId)) {
            m_selectedMarkId.reset();
            m_renderer.SetSelectedMarkId(std::nullopt);
            SaveAnnotationsForCurrentDocument();
            UpdateMarksMenu();
            UpdateChrome();
            InvalidateViewport();
        }
        break;
    case IDM_MARK_UNDO:
        if (m_annotations.Undo()) {
            if (m_selectedMarkId && !m_annotations.FindMark(*m_selectedMarkId)) {
                m_selectedMarkId.reset();
                m_renderer.SetSelectedMarkId(std::nullopt);
            }
            SaveAnnotationsForCurrentDocument();
            UpdateMarksMenu();
            UpdateChrome();
            InvalidateViewport();
        }
        break;
    case IDM_MARK_REDO:
        if (m_annotations.Redo()) {
            SaveAnnotationsForCurrentDocument();
            UpdateMarksMenu();
            UpdateChrome();
            InvalidateViewport();
        }
        break;
    case IDM_MARK_CLEAR_ALL:
        if (!m_annotations.Marks().empty()) {
            m_annotations.Clear();
            m_selectedMarkId.reset();
            m_renderer.SetSelectedMarkId(std::nullopt);
            SaveAnnotationsForCurrentDocument();
            UpdateMarksMenu();
            UpdateChrome();
            InvalidateViewport();
        }
        break;
    case IDM_MARK_EDIT_COLOR_YELLOW:
    case IDM_MARK_EDIT_COLOR_GREEN:
    case IDM_MARK_EDIT_COLOR_BLUE:
    case IDM_MARK_EDIT_COLOR_PINK:
    case IDM_MARK_EDIT_COLOR_RED:
        if (m_selectedMarkId) {
            MarkColor c{ 255, 235, 59 };
            if (commandId == IDM_MARK_EDIT_COLOR_GREEN) c = MarkColor{ 102, 187, 106 };
            else if (commandId == IDM_MARK_EDIT_COLOR_BLUE) c = MarkColor{ 66, 165, 245 };
            else if (commandId == IDM_MARK_EDIT_COLOR_PINK) c = MarkColor{ 236, 64, 122 };
            else if (commandId == IDM_MARK_EDIT_COLOR_RED) c = MarkColor{ 229, 57, 53 };
            if (m_annotations.UpdateMarkColor(*m_selectedMarkId, c)) {
                SaveAnnotationsForCurrentDocument();
                UpdateChrome();
                InvalidateViewport();
            }
        }
        break;
    case IDM_MARK_EDIT_STYLE_HIGHLIGHT:
    case IDM_MARK_EDIT_STYLE_UNDERLINE:
    case IDM_MARK_EDIT_STYLE_BOX:
        if (m_selectedMarkId) {
            MarkStyle s = MarkStyle::Highlight;
            if (commandId == IDM_MARK_EDIT_STYLE_UNDERLINE) s = MarkStyle::Underline;
            else if (commandId == IDM_MARK_EDIT_STYLE_BOX) s = MarkStyle::Box;
            if (m_annotations.UpdateMarkStyle(*m_selectedMarkId, s)) {
                SaveAnnotationsForCurrentDocument();
                UpdateMarksMenu();
                UpdateChrome();
                InvalidateViewport();
            }
        }
        break;
    default:
        break;
    }
}

void AppWindow::HandleKeyDown(WPARAM vk) {
    if (vk == VK_ESCAPE) {
        if (m_renderer.GetActiveSelection().hasSelection || m_selectedMarkId.has_value()) {
            m_renderer.ClearActiveSelection();
            m_selectedMarkId.reset();
            m_renderer.SetSelectedMarkId(std::nullopt);
            InvalidateViewport();
            return;
        }
        if (m_document.IsOpen()) {
            CloseDocument();
        } else {
            PostMessageW(m_frameHwnd, WM_CLOSE, 0, 0);
        }
        return;
    }

    if (vk == VK_DELETE && m_selectedMarkId) {
        HandleCommand(IDM_MARK_DELETE);
        return;
    }

    if (!m_document.IsOpen()) {
        return;
    }

    const float lineStep = static_cast<float>(ScaleDip(48, m_dpi));
    switch (vk) {
    case VK_PRIOR: // PageUp
        HandleCommand(IDM_NAV_PREV);
        break;
    case VK_NEXT: // PageDown
        HandleCommand(IDM_NAV_NEXT);
        break;
    case VK_HOME:
        HandleCommand(IDM_NAV_FIRST);
        break;
    case VK_END:
        HandleCommand(IDM_NAV_LAST);
        break;
    case VK_UP:
        m_renderer.ScrollBy(0.0f, -lineStep);
        UpdateScrollBars();
        UpdateChrome();
        InvalidateViewport();
        break;
    case VK_DOWN:
        m_renderer.ScrollBy(0.0f, lineStep);
        UpdateScrollBars();
        UpdateChrome();
        InvalidateViewport();
        break;
    case VK_LEFT:
        m_renderer.ScrollBy(-lineStep, 0.0f);
        UpdateScrollBars();
        InvalidateViewport();
        break;
    case VK_RIGHT:
        m_renderer.ScrollBy(lineStep, 0.0f);
        UpdateScrollBars();
        InvalidateViewport();
        break;
    default:
        break;
    }
}

void AppWindow::HandleMouseWheel(WPARAM wParam, LPARAM lParam, bool horizontal) {
    if (!m_document.IsOpen()) {
        return;
    }

    const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
    const WORD keys = GET_KEYSTATE_WPARAM(wParam);

    if (!horizontal && (keys & MK_CONTROL) != 0) {
        POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ScreenToClient(m_viewportHwnd, &pt);

        const float steps = static_cast<float>(delta) / static_cast<float>(WHEEL_DELTA);
        const float factor = std::pow(1.15f, steps);
        const float targetZoom = m_renderer.EffectiveZoom() * factor;

        m_renderer.ZoomAtViewportPoint(targetZoom, static_cast<float>(pt.x), static_cast<float>(pt.y));
        SaveZoomPreference();
        UpdateScrollBars();
        UpdateChrome();
        InvalidateViewport();
        return;
    }

    const bool shiftHeld = (keys & MK_SHIFT) != 0;
    const float scrollPerNotch = static_cast<float>(ScaleDip(96, m_dpi));

    if (horizontal || shiftHeld) {
        m_wheelAccumX += delta;
        const float px = (static_cast<float>(m_wheelAccumX) / static_cast<float>(WHEEL_DELTA)) * scrollPerNotch;
        m_wheelAccumX = 0;
        m_renderer.ScrollBy(horizontal ? px : -px, 0.0f);
    } else {
        m_wheelAccumY += delta;
        const float px = -(static_cast<float>(m_wheelAccumY) / static_cast<float>(WHEEL_DELTA)) * scrollPerNotch;
        m_wheelAccumY = 0;
        m_renderer.ScrollBy(0.0f, px);
    }

    UpdateScrollBars();
    UpdateChrome();
    InvalidateViewport();
}

void AppWindow::HandleScrollBar(int bar, WPARAM wParam) {
    if (!m_document.IsOpen() || m_updatingScrollBars) {
        return;
    }

    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_ALL;
    if (!GetScrollInfo(m_viewportHwnd, bar, &si)) {
        return;
    }

    const int lineStep = ScaleDip(40, m_dpi);
    int pos = si.nPos;
    switch (LOWORD(wParam)) {
    case SB_TOP:
        pos = si.nMin;
        break;
    case SB_BOTTOM:
        pos = si.nMax;
        break;
    case SB_LINEUP:
        pos -= lineStep;
        break;
    case SB_LINEDOWN:
        pos += lineStep;
        break;
    case SB_PAGEUP:
        pos -= static_cast<int>(si.nPage);
        break;
    case SB_PAGEDOWN:
        pos += static_cast<int>(si.nPage);
        break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION:
        pos = si.nTrackPos;
        break;
    default:
        return;
    }

    const ScrollMetrics m = m_renderer.GetScrollMetrics();
    if (bar == SB_VERT) {
        m_renderer.SetScrollPosition(m.scrollX, static_cast<float>(pos));
    } else {
        m_renderer.SetScrollPosition(static_cast<float>(pos), m.scrollY);
    }

    UpdateScrollBars();
    UpdateChrome();
    InvalidateViewport();
}

void AppWindow::HandleMouseDown(int x, int y) {
    SetFocus(m_viewportHwnd);
    if (!m_document.IsOpen()) {
        return;
    }

    const FloatingAction toolbarAction = m_renderer.HitTestFloatingToolbar(
        static_cast<float>(x),
        static_cast<float>(y));
    if (toolbarAction != FloatingAction::None) {
        ExecuteFloatingAction(toolbarAction);
        return;
    }

    if (const auto noteHit = m_renderer.HitTestNoteTarget(static_cast<float>(x), static_cast<float>(y))) {
        m_selectedMarkId = *noteHit;
        m_renderer.SetSelectedMarkId(m_selectedMarkId);
        m_renderer.ClearActiveSelection();
        UpdateMarksMenu();
        UpdateChrome();
        InvalidateViewport();
        if (m_drawerOpen && m_drawerEditHwnd) {
            SetFocus(m_drawerEditHwnd);
        } else {
            ExecuteFloatingAction(FloatingAction::AddNote);
        }
        return;
    }

    uint32_t pageIdx = 0;
    float normX = 0.0f;
    float normY = 0.0f;
    if (!m_renderer.ViewportPointToPageNormalized(
            static_cast<float>(x),
            static_cast<float>(y),
            pageIdx,
            normX,
            normY)) {
        m_renderer.ClearActiveSelection();
        m_selectedMarkId.reset();
        m_renderer.SetSelectedMarkId(std::nullopt);
        InvalidateViewport();
        return;
    }

    m_selectedMarkId = m_annotations.HitTest(pageIdx, normX, normY);
    m_renderer.SetSelectedMarkId(m_selectedMarkId);

    m_isDraggingSelection = true;
    m_renderer.SetSelectionDragging(true);
    m_dragPageIndex = pageIdx;
    m_dragStartNormX = normX;
    m_dragStartNormY = normY;
    m_renderer.SetActiveSelection(ActiveSelection{
        true,
        pageIdx,
        NormalizedRect{ normX, normY, normX, normY }
    });
    SetCapture(m_viewportHwnd);
    InvalidateViewport();
}

void AppWindow::HandleMouseMove(int x, int y) {
    if (!m_isDraggingSelection) {
        const bool hoverChanged = m_renderer.UpdateFloatingToolbarHover(
            static_cast<float>(x),
            static_cast<float>(y));
        const bool onToolbar = m_renderer.HitTestFloatingToolbar(
            static_cast<float>(x),
            static_cast<float>(y)) != FloatingAction::None;
        const bool onNote = m_renderer.HitTestNoteTarget(
            static_cast<float>(x),
            static_cast<float>(y)).has_value();
        SetCursor(LoadCursorW(nullptr, (onToolbar || onNote) ? IDC_HAND : IDC_ARROW));
        if (hoverChanged) {
            InvalidateViewport();
        }
        return;
    }

    float normX = 0.0f;
    float normY = 0.0f;
    if (!m_renderer.ViewportPointToPageNormalizedClamped(
            static_cast<float>(x),
            static_cast<float>(y),
            m_dragPageIndex,
            normX,
            normY)) {
        return;
    }

    m_renderer.SetActiveSelection(ActiveSelection{
        true,
        m_dragPageIndex,
        NormalizedRect{ m_dragStartNormX, m_dragStartNormY, normX, normY }
    });
    InvalidateViewport();
}

void AppWindow::HandleMouseUp(int x, int y) {
    if (!m_isDraggingSelection) {
        return;
    }

    ReleaseCapture();
    m_isDraggingSelection = false;
    m_renderer.SetSelectionDragging(false);

    float normX = 0.0f;
    float normY = 0.0f;
    if (m_renderer.ViewportPointToPageNormalizedClamped(
            static_cast<float>(x),
            static_cast<float>(y),
            m_dragPageIndex,
            normX,
            normY)) {
        m_renderer.SetActiveSelection(ActiveSelection{
            true,
            m_dragPageIndex,
            NormalizedRect{ m_dragStartNormX, m_dragStartNormY, normX, normY }
        });
    }

    const auto sel = m_renderer.GetActiveSelection();
    if (!sel.hasSelection || (sel.rect.Width() < 0.005f && sel.rect.Height() < 0.005f)) {
        m_renderer.ClearActiveSelection();
        UpdateMarksMenu();
        UpdateChrome();
        InvalidateViewport();
        return;
    }

    m_selectedMarkId.reset();
    m_renderer.SetSelectedMarkId(std::nullopt);
    UpdateMarksMenu();
    UpdateChrome();
    InvalidateViewport();
}

void AppWindow::ShowSelectionContextMenu(int screenX, int screenY) {
    const bool hasSel = m_renderer.GetActiveSelection().hasSelection;
    const bool hasMark = m_selectedMarkId.has_value();
    if (!hasSel && !hasMark) {
        return;
    }

    UniqueMenu popup(CreatePopupMenu());
    if (hasSel) {
        AppendMenuW(popup.get(), MF_STRING, IDM_MARK_HIGHLIGHT_YELLOW, L"Highlight (Yellow)");
        AppendMenuW(popup.get(), MF_STRING, IDM_MARK_HIGHLIGHT_GREEN, L"Highlight (Green)");
        AppendMenuW(popup.get(), MF_STRING, IDM_MARK_HIGHLIGHT_BLUE, L"Highlight (Blue)");
        AppendMenuW(popup.get(), MF_STRING, IDM_MARK_HIGHLIGHT_PINK, L"Highlight (Pink)");
        AppendMenuW(popup.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(popup.get(), MF_STRING, IDM_MARK_UNDERLINE, L"Underline");
        AppendMenuW(popup.get(), MF_STRING, IDM_MARK_BOX, L"Box Outline");
        AppendMenuW(popup.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(popup.get(), MF_STRING, IDM_MARK_COPY_TEXT, L"Copy Text (OCR)\tCtrl+Shift+C");
        AppendMenuW(popup.get(), MF_STRING, IDM_MARK_COPY_IMAGE, L"Copy Image\tCtrl+C");
        AppendMenuW(popup.get(), MF_STRING, IDM_MARK_SNAP_WORDS, L"Snap Selection to Words (OCR)");
        AppendMenuW(popup.get(), MF_STRING, IDM_MARK_CLEAR_SELECTION, L"Clear Selection");
    } else if (hasMark) {
        UniqueMenu colorMenu(CreatePopupMenu());
        AppendMenuW(colorMenu.get(), MF_STRING, IDM_MARK_EDIT_COLOR_YELLOW, L"Yellow");
        AppendMenuW(colorMenu.get(), MF_STRING, IDM_MARK_EDIT_COLOR_GREEN, L"Green");
        AppendMenuW(colorMenu.get(), MF_STRING, IDM_MARK_EDIT_COLOR_BLUE, L"Blue");
        AppendMenuW(colorMenu.get(), MF_STRING, IDM_MARK_EDIT_COLOR_PINK, L"Pink");
        AppendMenuW(colorMenu.get(), MF_STRING, IDM_MARK_EDIT_COLOR_RED, L"Red");

        UniqueMenu styleMenu(CreatePopupMenu());
        AppendMenuW(styleMenu.get(), MF_STRING, IDM_MARK_EDIT_STYLE_HIGHLIGHT, L"Highlight");
        AppendMenuW(styleMenu.get(), MF_STRING, IDM_MARK_EDIT_STYLE_UNDERLINE, L"Underline");
        AppendMenuW(styleMenu.get(), MF_STRING, IDM_MARK_EDIT_STYLE_BOX, L"Box Outline");

        AppendMenuW(popup.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(colorMenu.release()), L"Change Color");
        AppendMenuW(popup.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(styleMenu.release()), L"Change Style");
        AppendMenuW(popup.get(), MF_STRING, IDM_MARK_COPY_TEXT, L"Copy Text (OCR)\tCtrl+Shift+C");
        AppendMenuW(popup.get(), MF_STRING, IDM_MARK_COPY_IMAGE, L"Copy Image\tCtrl+C");
        AppendMenuW(popup.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(popup.get(), MF_STRING, IDM_MARK_DELETE, L"Delete Mark\tDel");
    }

    TrackPopupMenu(
        popup.get(),
        TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON,
        screenX,
        screenY,
        0,
        m_frameHwnd,
        nullptr);
}

void AppWindow::ApplyMarkToActiveSelection(MarkStyle style, MarkColor color) {
    const auto sel = m_renderer.GetActiveSelection();
    if (!sel.hasSelection) {
        return;
    }
    const uint64_t id = m_annotations.AddMark(sel.pageIndex, sel.rect, style, color);
    m_selectedMarkId = id;
    m_renderer.SetSelectedMarkId(id);
    m_renderer.ClearActiveSelection();
    SaveAnnotationsForCurrentDocument();
    UpdateMarksMenu();
    UpdateChrome();
    InvalidateViewport();
}

void AppWindow::ExecuteFloatingAction(FloatingAction action) {
    const bool hasSel = m_renderer.GetActiveSelection().hasSelection;

    auto applyOrEditColor = [&](MarkColor color) {
        if (hasSel) {
            ApplyMarkToActiveSelection(MarkStyle::Highlight, color);
        } else if (m_selectedMarkId && m_annotations.UpdateMarkColor(*m_selectedMarkId, color)) {
            SaveAnnotationsForCurrentDocument();
            UpdateChrome();
            InvalidateViewport();
        }
    };

    switch (action) {
    case FloatingAction::HighlightYellow:
        applyOrEditColor(MarkColor{ 255, 235, 59 });
        break;
    case FloatingAction::HighlightGreen:
        applyOrEditColor(MarkColor{ 102, 187, 106 });
        break;
    case FloatingAction::HighlightBlue:
        applyOrEditColor(MarkColor{ 66, 165, 245 });
        break;
    case FloatingAction::HighlightPink:
        applyOrEditColor(MarkColor{ 236, 64, 122 });
        break;
    case FloatingAction::Underline:
        if (hasSel) {
            ApplyMarkToActiveSelection(MarkStyle::Underline, MarkColor{ 229, 57, 53 });
        } else if (m_selectedMarkId && m_annotations.UpdateMarkStyle(*m_selectedMarkId, MarkStyle::Underline)) {
            SaveAnnotationsForCurrentDocument();
            UpdateMarksMenu();
            UpdateChrome();
            InvalidateViewport();
        }
        break;
    case FloatingAction::Box:
        if (hasSel) {
            ApplyMarkToActiveSelection(MarkStyle::Box, MarkColor{ 30, 136, 229 });
        } else if (m_selectedMarkId && m_annotations.UpdateMarkStyle(*m_selectedMarkId, MarkStyle::Box)) {
            SaveAnnotationsForCurrentDocument();
            UpdateMarksMenu();
            UpdateChrome();
            InvalidateViewport();
        }
        break;
    case FloatingAction::AddNote: {
        if (hasSel) {
            ApplyMarkToActiveSelection(MarkStyle::Highlight, MarkColor{ 255, 235, 59 });
        }
        if (m_selectedMarkId) {
            const PageMark* mark = m_annotations.FindMark(*m_selectedMarkId);
            std::wstring noteText = mark ? mark->note : L"";
            if (PromptForMarkNote(noteText)) {
                m_annotations.UpdateMarkNote(*m_selectedMarkId, noteText);
                SaveAnnotationsForCurrentDocument();
                UpdateMarksMenu();
                UpdateChrome();
                InvalidateViewport();
            }
        }
        break;
    }
    case FloatingAction::CopyImage:
        CopySelectedRegionToClipboard();
        break;
    case FloatingAction::CopyText:
        CopySelectedTextViaOcr();
        break;
    case FloatingAction::DeleteMark:
        HandleCommand(IDM_MARK_DELETE);
        break;
    default:
        break;
    }
}

bool AppWindow::PromptForMarkNote(std::wstring& inOutNote) {
    struct DialogState {
        bool accepted = false;
        bool done = false;
        std::wstring text;
        HWND editHwnd = nullptr;
    } state{ false, false, inOutNote, nullptr };

    static constexpr wchar_t kNoteDlgClass[] = L"NativePdfViewerNoteDialog";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) -> LRESULT {
        auto* st = reinterpret_cast<DialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            st = static_cast<DialogState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        }
        switch (msg) {
        case WM_COMMAND: {
            const WORD id = LOWORD(wParam);
            if (id == IDOK && st) {
                const int len = GetWindowTextLengthW(st->editHwnd);
                std::wstring buf(static_cast<size_t>(std::max(0, len)) + 1, L'\0');
                if (len > 0) {
                    GetWindowTextW(st->editHwnd, buf.data(), len + 1);
                }
                buf.resize(static_cast<size_t>(std::max(0, len)));
                st->text = std::move(buf);
                st->accepted = true;
                st->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDCANCEL && st) {
                st->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            if (st) {
                st->done = true;
            }
            DestroyWindow(hwnd);
            return 0;
        default:
            break;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    };
    wc.hInstance = m_instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kNoteDlgClass;
    RegisterClassExW(&wc);

    RECT parentRc{};
    GetWindowRect(m_frameHwnd, &parentRc);
    const int dlgW = ScaleDip(380, m_dpi);
    const int dlgH = ScaleDip(220, m_dpi);
    const int dlgX = parentRc.left + ((parentRc.right - parentRc.left) - dlgW) / 2;
    const int dlgY = parentRc.top + ((parentRc.bottom - parentRc.top) - dlgH) / 2;

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        kNoteDlgClass,
        L"Sticky Note",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        dlgX,
        dlgY,
        dlgW,
        dlgH,
        m_frameHwnd,
        nullptr,
        m_instance,
        &state);
    if (!dlg) {
        return false;
    }

    const int pad = ScaleDip(12, m_dpi);
    const int btnW = ScaleDip(80, m_dpi);
    const int btnH = ScaleDip(28, m_dpi);
    RECT clientRc{};
    GetClientRect(dlg, &clientRc);
    const int cw = clientRc.right - clientRc.left;
    const int ch = clientRc.bottom - clientRc.top;

    state.editHwnd = CreateWindowExW(
        WS_EX_CLIENTEDGE,
        L"EDIT",
        inOutNote.c_str(),
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_LEFT | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN,
        pad,
        pad,
        cw - 2 * pad,
        ch - 3 * pad - btnH,
        dlg,
        nullptr,
        m_instance,
        nullptr);

    CreateWindowExW(
        0,
        L"BUTTON",
        L"Save",
        WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
        cw - 2 * pad - 2 * btnW,
        ch - pad - btnH,
        btnW,
        btnH,
        dlg,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDOK)),
        m_instance,
        nullptr);

    CreateWindowExW(
        0,
        L"BUTTON",
        L"Cancel",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        cw - pad - btnW,
        ch - pad - btnH,
        btnW,
        btnH,
        dlg,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDCANCEL)),
        m_instance,
        nullptr);

    EnableWindow(m_frameHwnd, FALSE);
    SetFocus(state.editHwnd);

    MSG msg{};
    while (!state.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            SendMessageW(dlg, WM_CLOSE, 0, 0);
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    EnableWindow(m_frameHwnd, TRUE);
    SetForegroundWindow(m_frameHwnd);
    SetFocus(m_viewportHwnd);

    if (state.accepted) {
        inOutNote = std::move(state.text);
        return true;
    }
    return false;
}

void AppWindow::CopySelectedRegionToClipboard() {
    if (!m_document.IsOpen()) {
        return;
    }

    uint32_t pageIdx = 0;
    NormalizedRect region{};
    const auto sel = m_renderer.GetActiveSelection();
    if (sel.hasSelection) {
        pageIdx = sel.pageIndex;
        region = sel.rect;
    } else if (m_selectedMarkId) {
        const PageMark* mark = m_annotations.FindMark(*m_selectedMarkId);
        if (!mark) {
            return;
        }
        pageIdx = mark->pageIndex;
        region = mark->rect;
    } else {
        return;
    }

    const float renderScale = std::max(2.0f, (static_cast<float>(m_dpi) / 96.0f) * m_renderer.EffectiveZoom());
    RegionContextPayload payload;
    if (FAILED(m_renderer.CaptureRegionPayload(m_document, pageIdx, region, renderScale, false, payload))) {
        return;
    }

    const size_t stride = static_cast<size_t>(payload.widthPx) * 4ull;
    const size_t pixelBytes = stride * static_cast<size_t>(payload.heightPx);
    const size_t totalBytes = sizeof(BITMAPINFOHEADER) + pixelBytes;

    struct GlobalMemGuard {
        HGLOBAL h = nullptr;
        explicit GlobalMemGuard(HGLOBAL ptr) noexcept : h(ptr) {}
        ~GlobalMemGuard() {
            if (h) {
                GlobalFree(h);
            }
        }
        GlobalMemGuard(const GlobalMemGuard&) = delete;
        GlobalMemGuard& operator=(const GlobalMemGuard&) = delete;
    };

    GlobalMemGuard mem(GlobalAlloc(GMEM_MOVEABLE, totalBytes));
    if (!mem.h) {
        return;
    }

    void* raw = GlobalLock(mem.h);
    if (!raw) {
        return;
    }

    auto* bih = static_cast<BITMAPINFOHEADER*>(raw);
    *bih = BITMAPINFOHEADER{};
    bih->biSize = sizeof(BITMAPINFOHEADER);
    bih->biWidth = static_cast<LONG>(payload.widthPx);
    bih->biHeight = static_cast<LONG>(payload.heightPx); // positive = bottom-up DIB
    bih->biPlanes = 1;
    bih->biBitCount = 32;
    bih->biCompression = BI_RGB;
    bih->biSizeImage = static_cast<DWORD>(pixelBytes);

    auto* dstPixels = static_cast<uint8_t*>(raw) + sizeof(BITMAPINFOHEADER);
    for (uint32_t row = 0; row < payload.heightPx; ++row) {
        const uint32_t srcRow = payload.heightPx - 1 - row;
        std::memcpy(
            dstPixels + static_cast<size_t>(row) * stride,
            payload.bgraPixels.data() + static_cast<size_t>(srcRow) * stride,
            stride);
    }

    GlobalUnlock(mem.h);

    if (!OpenClipboard(m_frameHwnd)) {
        return;
    }
    struct ClipboardGuard {
        ~ClipboardGuard() { CloseClipboard(); }
    } clipGuard;

    EmptyClipboard();
    if (SetClipboardData(CF_DIB, mem.h)) {
        // Clipboard now owns the HGLOBAL.
        mem.h = nullptr;
    }
}

void AppWindow::CopySelectedTextViaOcr() {
    if (!m_document.IsOpen()) {
        return;
    }

    uint32_t pageIdx = 0;
    NormalizedRect region{};
    const auto sel = m_renderer.GetActiveSelection();
    if (sel.hasSelection) {
        pageIdx = sel.pageIndex;
        region = sel.rect;
    } else if (m_selectedMarkId) {
        const PageMark* mark = m_annotations.FindMark(*m_selectedMarkId);
        if (!mark) {
            return;
        }
        pageIdx = mark->pageIndex;
        region = mark->rect;
    } else {
        return;
    }

    const float renderScale = std::max(2.0f, (static_cast<float>(m_dpi) / 96.0f) * m_renderer.EffectiveZoom());
    RegionContextPayload payload;
    if (FAILED(m_renderer.CaptureRegionPayload(m_document, pageIdx, region, renderScale, false, payload))) {
        return;
    }

    const OcrResultData ocr = m_ocrService.RecognizeBgraBuffer(payload.widthPx, payload.heightPx, payload.bgraPixels);
    if (!ocr.ok || ocr.text.empty()) {
        if (m_statusHwnd) {
            SendMessageW(m_statusHwnd, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(L"No text recognized in selected region"));
        }
        return;
    }

    const size_t bytes = (ocr.text.size() + 1) * sizeof(wchar_t);
    struct GlobalMemGuard {
        HGLOBAL h = nullptr;
        explicit GlobalMemGuard(HGLOBAL ptr) noexcept : h(ptr) {}
        ~GlobalMemGuard() {
            if (h) GlobalFree(h);
        }
        GlobalMemGuard(const GlobalMemGuard&) = delete;
        GlobalMemGuard& operator=(const GlobalMemGuard&) = delete;
    };
    GlobalMemGuard mem(GlobalAlloc(GMEM_MOVEABLE, bytes));
    if (!mem.h) {
        return;
    }
    void* raw = GlobalLock(mem.h);
    if (!raw) {
        return;
    }
    std::memcpy(raw, ocr.text.c_str(), bytes);
    GlobalUnlock(mem.h);

    if (OpenClipboard(m_frameHwnd)) {
        struct ClipboardGuard {
            ~ClipboardGuard() { CloseClipboard(); }
        } clipGuard;
        EmptyClipboard();
        if (SetClipboardData(CF_UNICODETEXT, mem.h)) {
            mem.h = nullptr;
        }
    }

    if (!sel.hasSelection && m_selectedMarkId) {
        const PageMark* mark = m_annotations.FindMark(*m_selectedMarkId);
        if (mark && mark->note.empty()) {
            m_annotations.UpdateMarkNote(*m_selectedMarkId, ocr.text);
            SaveAnnotationsForCurrentDocument();
        }
    }

    if (m_statusHwnd) {
        SendMessageW(m_statusHwnd, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(L"Copied OCR text to clipboard"));
    }
}

void AppWindow::SnapSelectionToWordsViaOcr() {
    if (!m_document.IsOpen()) {
        return;
    }
    const auto sel = m_renderer.GetActiveSelection();
    if (!sel.hasSelection) {
        return;
    }

    const float renderScale = std::max(2.0f, (static_cast<float>(m_dpi) / 96.0f) * m_renderer.EffectiveZoom());
    RegionContextPayload payload;
    if (FAILED(m_renderer.CaptureRegionPayload(m_document, sel.pageIndex, sel.rect, renderScale, false, payload))) {
        return;
    }

    const OcrResultData ocr = m_ocrService.RecognizeBgraBuffer(payload.widthPx, payload.heightPx, payload.bgraPixels);
    if (!ocr.ok || ocr.words.empty()) {
        return;
    }

    float minX = 1.0f;
    float minY = 1.0f;
    float maxX = 0.0f;
    float maxY = 0.0f;
    for (const auto& w : ocr.words) {
        minX = std::min(minX, w.rect.left);
        minY = std::min(minY, w.rect.top);
        maxX = std::max(maxX, w.rect.right);
        maxY = std::max(maxY, w.rect.bottom);
    }

    const float regW = sel.rect.Width();
    const float regH = sel.rect.Height();
    const NormalizedRect snapped{
        sel.rect.left + minX * regW,
        sel.rect.top + minY * regH,
        sel.rect.left + maxX * regW,
        sel.rect.top + maxY * regH
    };
    m_renderer.SetActiveSelection(ActiveSelection{ true, sel.pageIndex, snapped });
    InvalidateViewport();
}

LRESULT CALLBACK AppWindow::FrameWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    AppWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<AppWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->m_frameHwnd = hwnd;
    } else {
        self = reinterpret_cast<AppWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->HandleFrameMessage(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK AppWindow::ViewportWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    AppWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<AppWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->m_viewportHwnd = hwnd;
    } else {
        self = reinterpret_cast<AppWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->HandleViewportMessage(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT AppWindow::HandleFrameMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_SIZE:
        LayoutChildren();
        return 0;

    case WM_SETFOCUS:
        if (m_viewportHwnd) {
            SetFocus(m_viewportHwnd);
        }
        return 0;

    case WM_COMMAND:
        HandleCommand(LOWORD(wParam));
        return 0;

    case WM_DROPFILES: {
        ScopedDropHandle drop(reinterpret_cast<HDROP>(wParam));
        const UINT len = DragQueryFileW(drop.hDrop, 0, nullptr, 0);
        if (len > 0) {
            std::wstring path(len + 1, L'\0');
            if (DragQueryFileW(drop.hDrop, 0, path.data(), len + 1) > 0) {
                path.resize(len);
                OpenDocument(path);
            }
        }
        return 0;
    }

    case WM_DPICHANGED: {
        m_dpi = HIWORD(wParam);
        const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
        if (suggested) {
            SetWindowPos(
                m_frameHwnd,
                nullptr,
                suggested->left,
                suggested->top,
                suggested->right - suggested->left,
                suggested->bottom - suggested->top,
                SWP_NOZORDER | SWP_NOACTIVATE);
        }
        LayoutChildren();
        m_renderer.SetDpi(m_dpi);
        UpdateScrollBars();
        UpdateChrome();
        InvalidateViewport();
        return 0;
    }

    case WM_SETTINGCHANGE:
        if (lParam != 0 && wcscmp(reinterpret_cast<LPCWSTR>(lParam), L"ImmersiveColorSet") == 0) {
            m_renderer.SetAnnotations(&m_annotations);
    UpdateThemeFromSystem();
        }
        return 0;

    case WM_DESTROY:
        SaveCurrentDocumentPosition();
        SaveAnnotationsForCurrentDocument();
        m_renderer.Shutdown();
        m_document.Close();
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcW(m_frameHwnd, msg, wParam, lParam);
    }
}

LRESULT AppWindow::HandleViewportMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;

    case WM_SIZE: {
        const uint32_t w = static_cast<uint32_t>(std::max<int>(1, LOWORD(lParam)));
        const uint32_t h = static_cast<uint32_t>(std::max<int>(1, HIWORD(lParam)));
        m_renderer.Resize(w, h);
        UpdateScrollBars();
        UpdateChrome();
        InvalidateViewport();
        return 0;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(m_viewportHwnd, &ps);
        m_renderer.Render();
        EndPaint(m_viewportHwnd, &ps);
        return 0;
    }

    case WM_LBUTTONDOWN:
        HandleMouseDown(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        return 0;

    case WM_MOUSEMOVE:
        HandleMouseMove(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        return 0;

    case WM_LBUTTONUP:
        HandleMouseUp(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        return 0;

    case WM_RBUTTONUP: {
        const int x = GET_X_LPARAM(lParam);
        const int y = GET_Y_LPARAM(lParam);
        if (!m_renderer.GetActiveSelection().hasSelection && m_document.IsOpen()) {
            uint32_t pageIdx = 0;
            float normX = 0.0f;
            float normY = 0.0f;
            if (m_renderer.ViewportPointToPageNormalized(
                    static_cast<float>(x),
                    static_cast<float>(y),
                    pageIdx,
                    normX,
                    normY)) {
                m_selectedMarkId = m_annotations.HitTest(pageIdx, normX, normY);
                m_renderer.SetSelectedMarkId(m_selectedMarkId);
                InvalidateViewport();
            }
        }
        POINT screenPt{ x, y };
        ClientToScreen(m_viewportHwnd, &screenPt);
        ShowSelectionContextMenu(screenPt.x, screenPt.y);
        return 0;
    }

    case WM_KEYDOWN:
        HandleKeyDown(wParam);
        return 0;

    case WM_MOUSEWHEEL:
        HandleMouseWheel(wParam, lParam, false);
        return 0;

    case WM_MOUSEHWHEEL:
        HandleMouseWheel(wParam, lParam, true);
        return 0;

    case WM_VSCROLL:
        HandleScrollBar(SB_VERT, wParam);
        return 0;

    case WM_HSCROLL:
        HandleScrollBar(SB_HORZ, wParam);
        return 0;

    default:
        return DefWindowProcW(m_viewportHwnd, msg, wParam, lParam);
    }
}

} // namespace reader
