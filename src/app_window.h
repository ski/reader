#pragma once

#include "annotations.h"
#include "ocr_service.h"
#include "pdf_document.h"
#include "recent_files.h"
#include "renderer.h"
#include "viewer_state.h"

#include <memory>
#include <optional>
#include <string>

#include <windows.h>

namespace reader {

struct UniqueMenuDeleter {
    void operator()(HMENU menu) const noexcept {
        if (menu) {
            DestroyMenu(menu);
        }
    }
};
using UniqueMenu = std::unique_ptr<std::remove_pointer_t<HMENU>, UniqueMenuDeleter>;

struct UniqueAccelDeleter {
    void operator()(HACCEL accel) const noexcept {
        if (accel) {
            DestroyAcceleratorTable(accel);
        }
    }
};
using UniqueAccel = std::unique_ptr<std::remove_pointer_t<HACCEL>, UniqueAccelDeleter>;

class AppWindow {
public:
    AppWindow() = default;
    ~AppWindow() = default;

    AppWindow(const AppWindow&) = delete;
    AppWindow& operator=(const AppWindow&) = delete;

    bool Create(HINSTANCE instance, int showCmd, const std::wstring& initialFilePath);
    HACCEL AcceleratorTable() const noexcept { return m_accel.get(); }
    HWND FrameHwnd() const noexcept { return m_frameHwnd; }

private:
    static LRESULT CALLBACK FrameWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK ViewportWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    LRESULT HandleFrameMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleViewportMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void CreateMenusAndAccelerators();
    void CreateNotesDrawer();
    void UpdateRecentFilesMenu();
    void UpdateMarksMenu();
    void UpdateNotesDrawer();
    void ToggleNotesDrawer();
    void LayoutChildren();
    void UpdateThemeFromSystem();
    void UpdateScrollBars();
    void UpdateChrome();
    void InvalidateViewport() noexcept;
    void SaveZoomPreference() const;
    void SaveCurrentDocumentPosition() const;
    void SaveAnnotationsForCurrentDocument() const;

    bool OpenDocument(const std::wstring& filePath);
    void CloseDocument();
    void ShowOpenFileDialog();

    void HandleCommand(WORD commandId);
    void HandleKeyDown(WPARAM vk);
    void HandleMouseWheel(WPARAM wParam, LPARAM lParam, bool horizontal);
    void HandleScrollBar(int bar, WPARAM wParam);
    void HandleMouseDown(int x, int y);
    void HandleMouseMove(int x, int y);
    void HandleMouseUp(int x, int y);
    void ShowSelectionContextMenu(int screenX, int screenY);
    void ApplyMarkToActiveSelection(MarkStyle style, MarkColor color);
    void ExecuteFloatingAction(FloatingAction action);
    bool PromptForMarkNote(std::wstring& inOutNote);
    void CopySelectedRegionToClipboard();
    void CopySelectedTextViaOcr();
    void SnapSelectionToWordsViaOcr();

    HINSTANCE m_instance = nullptr;
    HWND m_frameHwnd = nullptr;
    HWND m_viewportHwnd = nullptr;
    HWND m_statusHwnd = nullptr;
    HWND m_drawerHwnd = nullptr;
    HWND m_drawerListHwnd = nullptr;
    HWND m_drawerEditHwnd = nullptr;
    HWND m_drawerSaveBtnHwnd = nullptr;
    HWND m_drawerDeleteBtnHwnd = nullptr;
    HWND m_drawerAgentBtnHwnd = nullptr;
    bool m_drawerOpen = false;
    bool m_updatingDrawer = false;

    UniqueMenu m_menuBar;
    HMENU m_recentMenu = nullptr;
    HMENU m_marksMenu = nullptr;
    UniqueAccel m_accel;

    uint32_t m_dpi = 96;
    int m_wheelAccumY = 0;
    int m_wheelAccumX = 0;
    bool m_updatingScrollBars = false;
    bool m_isDraggingSelection = false;
    uint32_t m_dragPageIndex = 0;
    float m_dragStartNormX = 0.0f;
    float m_dragStartNormY = 0.0f;
    std::optional<uint64_t> m_selectedMarkId;

    RecentFilesStore m_recentFiles;
    ViewerStateStore m_stateStore;
    AnnotationStore m_annotations;
    OcrService m_ocrService;
    PdfDocumentWrapper m_document;
    Renderer m_renderer;
};

} // namespace reader
