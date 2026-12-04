#pragma once

#include "annotations.h"
#include "pdf_document.h"

#include <cstddef>
#include <cstdint>
#include <list>
#include <optional>
#include <unordered_map>
#include <vector>

#include <d2d1_1.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <windows.h>

#include <winrt/base.h>

namespace reader {

enum class ZoomMode {
    Custom,
    FitWidth,
    FitPage
};

struct ScrollMetrics {
    float contentWidthPx = 0.0f;
    float contentHeightPx = 0.0f;
    float viewportWidthPx = 0.0f;
    float viewportHeightPx = 0.0f;
    float scrollX = 0.0f;
    float scrollY = 0.0f;
};

struct PageLayoutRect {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};

struct ActiveSelection {
    bool hasSelection = false;
    uint32_t pageIndex = 0;
    NormalizedRect rect;
};

enum class FloatingAction {
    None,
    HighlightYellow,
    HighlightGreen,
    HighlightBlue,
    HighlightPink,
    Underline,
    Box,
    AddNote,
    CopyImage,
    CopyText,
    DeleteMark
};

struct RegionContextPayload {
    std::wstring filePath;
    uint32_t pageIndex = 0;
    NormalizedRect rect;
    uint32_t widthPx = 0;
    uint32_t heightPx = 0;
    std::vector<uint8_t> bgraPixels;
    std::vector<uint8_t> pngBytes;
};

class Renderer {
public:
    static constexpr float kMinZoom = 0.25f;
    static constexpr float kMaxZoom = 5.0f;
    static constexpr size_t kMaxCacheEntries = 5;
    static constexpr size_t kMaxCacheMemoryBytes = 128ull * 1024ull * 1024ull;

    Renderer() = default;
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    HRESULT InitializeForWindow(HWND viewportHwnd, uint32_t widthPx, uint32_t heightPx, uint32_t dpi);
    HRESULT InitializeHeadless();
    void Shutdown() noexcept;

    HRESULT Resize(uint32_t widthPx, uint32_t heightPx);
    void SetDpi(uint32_t dpi);
    uint32_t Dpi() const noexcept { return m_dpi; }

    void SetDarkTheme(bool dark);
    bool IsDarkTheme() const noexcept { return m_darkTheme; }

    void SetDocument(const PdfDocumentWrapper* document);
    void ClearDocument();

    void SetZoomMode(ZoomMode mode);
    ZoomMode GetZoomMode() const noexcept { return m_zoomMode; }
    float CustomZoom() const noexcept { return m_customZoom; }
    void SetCustomZoom(float zoom);
    void ZoomAtViewportPoint(float newZoom, float cursorXPx, float cursorYPx);
    void ZoomIn();
    void ZoomOut();
    void ResetZoom();
    float EffectiveZoom() const noexcept;

    void ScrollBy(float dxPx, float dyPx);
    void SetScrollPosition(float xPx, float yPx);
    void ScrollToPage(uint32_t pageIndex);
    uint32_t CurrentPageIndex() const noexcept;
    ScrollMetrics GetScrollMetrics() const noexcept;

    void SetAnnotations(const AnnotationStore* store) noexcept { m_annotations = store; }
    void SetSelectedMarkId(std::optional<uint64_t> markId) noexcept { m_selectedMarkId = markId; }
    void SetActiveSelection(const ActiveSelection& selection) noexcept;
    void ClearActiveSelection() noexcept;
    const ActiveSelection& GetActiveSelection() const noexcept { return m_activeSelection; }
    void SetSelectionDragging(bool dragging) noexcept { m_isDraggingSelection = dragging; }

    void RebuildFloatingToolbarLayout();
    bool IsFloatingToolbarVisible() const noexcept { return m_toolbarVisible; }
    D2D1_RECT_F FloatingToolbarRect() const noexcept { return m_toolbarRect; }
    FloatingAction HitTestFloatingToolbar(float viewportXPx, float viewportYPx) const noexcept;
    bool UpdateFloatingToolbarHover(float viewportXPx, float viewportYPx) noexcept;

    struct NoteHitTarget {
        uint64_t markId = 0;
        D2D1_RECT_F rect{};
        bool isMarginCard = false;
    };
    void RebuildNoteTargets();
    const std::vector<NoteHitTarget>& NoteTargets() const noexcept { return m_noteTargets; }
    std::optional<uint64_t> HitTestNoteTarget(float viewportXPx, float viewportYPx) const noexcept;

    bool ViewportPointToPageNormalized(
        float viewportXPx,
        float viewportYPx,
        uint32_t& outPageIndex,
        float& outNormX,
        float& outNormY) const noexcept;
    bool ViewportPointToPageNormalizedClamped(
        float viewportXPx,
        float viewportYPx,
        uint32_t pageIndex,
        float& outNormX,
        float& outNormY) const noexcept;
    bool PageNormalizedToViewportRect(
        uint32_t pageIndex,
        const NormalizedRect& nr,
        D2D1_RECT_F& outRect) const noexcept;

    HRESULT Render();

    // Headless verification helper: renders a page at the given pixel dimensions
    // and reads back tightly packed BGRA8 pixels (4 bytes per pixel, top-down).
    HRESULT RenderPageToBgraBuffer(
        const PdfDocumentWrapper& doc,
        uint32_t pageIndex,
        uint32_t widthPx,
        uint32_t heightPx,
        std::vector<uint8_t>& outBgra);

    HRESULT CaptureRegionPayload(
        const PdfDocumentWrapper& doc,
        uint32_t pageIndex,
        const NormalizedRect& region,
        float scaleFactor,
        bool encodePng,
        RegionContextPayload& outPayload);

    static HRESULT EncodeBgraToPng(
        uint32_t widthPx,
        uint32_t heightPx,
        const std::vector<uint8_t>& bgra,
        std::vector<uint8_t>& outPng);

    size_t CacheEntryCount() const noexcept { return m_cacheMap.size(); }
    size_t CacheMemoryBytes() const noexcept { return m_cacheMemoryBytes; }

private:
    struct CacheKey {
        uint32_t pageIndex = 0;
        uint32_t widthPx = 0;
        uint32_t heightPx = 0;

        bool operator==(const CacheKey& other) const noexcept {
            return pageIndex == other.pageIndex &&
                   widthPx == other.widthPx &&
                   heightPx == other.heightPx;
        }
    };

    struct CacheKeyHash {
        size_t operator()(const CacheKey& k) const noexcept {
            size_t h = std::hash<uint32_t>{}(k.pageIndex);
            h ^= std::hash<uint32_t>{}(k.widthPx) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<uint32_t>{}(k.heightPx) + 0x9e3779b9 + (h << 6) + (h >> 2);
            return h;
        }
    };

    struct CacheEntry {
        CacheKey key;
        winrt::com_ptr<ID2D1Bitmap1> bitmap;
        size_t byteSize = 0;
    };

    HRESULT CreateDeviceResources();
    void ReleaseDeviceResources() noexcept;
    HRESULT CreateSwapChainAndTarget(uint32_t widthPx, uint32_t heightPx);
    HRESULT CreateTargetBitmapForSwapChain();
    HRESULT RecreateDeviceAndSwapChain();
    HRESULT CreateBrushesAndTextFormat();

    float DpiScale() const noexcept { return static_cast<float>(m_dpi) / 96.0f; }
    float ComputeFitZoom(ZoomMode mode) const noexcept;
    void UpdateLayout();
    void ClampScroll() noexcept;

    winrt::com_ptr<ID2D1Bitmap1> GetOrRenderPageBitmap(
        const PdfDocumentWrapper& doc,
        uint32_t pageIndex,
        uint32_t targetWidthPx,
        uint32_t targetHeightPx,
        HRESULT& outHr);

    void EvictCacheIfNeeded(size_t incomingBytes);
    void ClearCache() noexcept;
    void PurgeStaleResolutionEntries() noexcept;

    static bool IsDeviceLostError(HRESULT hr) noexcept;

    HWND m_hwnd = nullptr;
    bool m_headless = false;
    uint32_t m_viewportWidthPx = 1;
    uint32_t m_viewportHeightPx = 1;
    uint32_t m_dpi = 96;
    bool m_darkTheme = false;

    const PdfDocumentWrapper* m_document = nullptr;
    ZoomMode m_zoomMode = ZoomMode::FitWidth;
    float m_customZoom = 1.0f;

    std::vector<PageLayoutRect> m_pageRects;
    float m_contentWidthPx = 0.0f;
    float m_contentHeightPx = 0.0f;
    float m_scrollX = 0.0f;
    float m_scrollY = 0.0f;

    // Direct3D / DXGI / Direct2D / DirectWrite resources
    winrt::com_ptr<ID3D11Device> m_d3dDevice;
    winrt::com_ptr<ID3D11DeviceContext> m_d3dContext;
    winrt::com_ptr<IDXGIDevice> m_dxgiDevice;
    winrt::com_ptr<IDXGISwapChain1> m_swapChain;

    winrt::com_ptr<ID2D1Factory1> m_d2dFactory;
    winrt::com_ptr<ID2D1Device> m_d2dDevice;
    winrt::com_ptr<ID2D1DeviceContext> m_d2dContext;
    winrt::com_ptr<ID2D1DeviceContext> m_pageContext;
    winrt::com_ptr<ID2D1Bitmap1> m_targetBitmap;

    winrt::com_ptr<ID2D1SolidColorBrush> m_shadowBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_borderBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_placeholderBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_emptyTextBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_markBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_selectionFillBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_selectionBorderBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_toolbarBgBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_toolbarBorderBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_toolbarHoverBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_toolbarTextBrush;
    winrt::com_ptr<IDWriteFactory> m_dwriteFactory;
    winrt::com_ptr<IDWriteTextFormat> m_emptyTextFormat;
    winrt::com_ptr<IDWriteTextFormat> m_toolbarTextFormat;
    winrt::com_ptr<IDWriteTextFormat> m_noteTextFormat;
    winrt::com_ptr<IDWriteInlineObject> m_noteEllipsisTrimming;

    struct FloatingButton {
        D2D1_RECT_F rect{};
        FloatingAction action = FloatingAction::None;
        bool isColorDot = false;
        MarkColor dotColor{};
        const wchar_t* label = L"";
    };

    const AnnotationStore* m_annotations = nullptr;
    std::optional<uint64_t> m_selectedMarkId;
    ActiveSelection m_activeSelection;
    bool m_isDraggingSelection = false;
    bool m_toolbarVisible = false;
    D2D1_RECT_F m_toolbarRect{};
    std::vector<FloatingButton> m_toolbarButtons;
    FloatingAction m_hoveredToolbarAction = FloatingAction::None;
    std::vector<NoteHitTarget> m_noteTargets;

    PdfNativeRenderer m_pdfRenderer;

    // LRU cache (front = most recently used, back = least recently used)
    std::list<CacheEntry> m_cacheList;
    std::unordered_map<CacheKey, std::list<CacheEntry>::iterator, CacheKeyHash> m_cacheMap;
    size_t m_cacheMemoryBytes = 0;
};

} // namespace reader
