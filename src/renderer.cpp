#include "renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <wincodec.h>
#include <winrt/Windows.Foundation.h>

namespace reader {

namespace {

constexpr float kPageGapDip = 16.0f;
constexpr float kViewportMarginDip = 20.0f;
constexpr float kShadowOffsetDip = 3.0f;
constexpr float kZoomStepFactor = 1.15f;
constexpr uint32_t kMaxBitmapEdgeCap = 4096u;

D2D1_COLOR_F CanvasColor(bool darkTheme) noexcept {
    if (darkTheme) {
        return D2D1::ColorF(0x202020);
    }
    return D2D1::ColorF(0xE8E8E8);
}

D2D1_COLOR_F EmptyTextColor(bool darkTheme) noexcept {
    if (darkTheme) {
        return D2D1::ColorF(0xBDBDBD);
    }
    return D2D1::ColorF(0x4A4A4A);
}

D2D1_COLOR_F BorderColor(bool darkTheme) noexcept {
    if (darkTheme) {
        return D2D1::ColorF(0x3A3A3A);
    }
    return D2D1::ColorF(0xC0C0C0);
}

D2D1_COLOR_F ShadowColor(bool darkTheme) noexcept {
    if (darkTheme) {
        return D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.45f);
    }
    return D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.16f);
}

} // namespace

Renderer::~Renderer() {
    Shutdown();
}

HRESULT Renderer::InitializeForWindow(HWND viewportHwnd, uint32_t widthPx, uint32_t heightPx, uint32_t dpi) {
    Shutdown();
    if (!viewportHwnd) {
        return E_INVALIDARG;
    }

    m_hwnd = viewportHwnd;
    m_headless = false;
    m_viewportWidthPx = std::max(1u, widthPx);
    m_viewportHeightPx = std::max(1u, heightPx);
    m_dpi = std::max(96u, dpi);

    HRESULT hr = CreateDeviceResources();
    if (FAILED(hr)) {
        Shutdown();
        return hr;
    }

    hr = CreateSwapChainAndTarget(m_viewportWidthPx, m_viewportHeightPx);
    if (FAILED(hr)) {
        Shutdown();
        return hr;
    }

    UpdateLayout();
    return S_OK;
}

HRESULT Renderer::InitializeHeadless() {
    Shutdown();
    m_hwnd = nullptr;
    m_headless = true;
    m_viewportWidthPx = 1;
    m_viewportHeightPx = 1;
    m_dpi = 96;

    HRESULT hr = CreateDeviceResources();
    if (FAILED(hr)) {
        Shutdown();
        return hr;
    }
    return S_OK;
}

void Renderer::Shutdown() noexcept {
    ClearCache();
    m_pdfRenderer.Reset();
    ReleaseDeviceResources();
    m_hwnd = nullptr;
    m_headless = false;
}

HRESULT Renderer::CreateDeviceResources() {
    D2D1_FACTORY_OPTIONS factoryOpts{};
#ifdef _DEBUG
    factoryOpts.debugLevel = D2D1_DEBUG_LEVEL_INFORMATION;
#endif

    HRESULT hr = D2D1CreateFactory(
        D2D1_FACTORY_TYPE_MULTI_THREADED,
        __uuidof(ID2D1Factory1),
        &factoryOpts,
        m_d2dFactory.put_void());
    if (FAILED(hr)) {
        return hr;
    }

    hr = DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(m_dwriteFactory.put()));
    if (FAILED(hr)) {
        return hr;
    }

    UINT creationFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#ifdef _DEBUG
    creationFlags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

    static constexpr D3D_FEATURE_LEVEL featureLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0
    };

    auto tryCreateD3D = [&](D3D_DRIVER_TYPE driverType, UINT flags) -> HRESULT {
        return D3D11CreateDevice(
            nullptr,
            driverType,
            nullptr,
            flags,
            featureLevels,
            static_cast<UINT>(std::size(featureLevels)),
            D3D11_SDK_VERSION,
            m_d3dDevice.put(),
            nullptr,
            m_d3dContext.put());
    };

    hr = tryCreateD3D(D3D_DRIVER_TYPE_HARDWARE, creationFlags);
#ifdef _DEBUG
    if (FAILED(hr)) {
        // Retry without debug layer if SDK debug layer is not installed.
        creationFlags &= ~D3D11_CREATE_DEVICE_DEBUG;
        hr = tryCreateD3D(D3D_DRIVER_TYPE_HARDWARE, creationFlags);
    }
#endif
    if (FAILED(hr)) {
        hr = tryCreateD3D(D3D_DRIVER_TYPE_WARP, creationFlags);
    }
    if (FAILED(hr)) {
        return hr;
    }

    m_dxgiDevice = m_d3dDevice.try_as<IDXGIDevice>();
    if (!m_dxgiDevice) {
        return E_NOINTERFACE;
    }

    hr = m_d2dFactory->CreateDevice(m_dxgiDevice.get(), m_d2dDevice.put());
    if (FAILED(hr)) {
        return hr;
    }

    hr = m_d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, m_d2dContext.put());
    if (FAILED(hr)) {
        return hr;
    }
    m_d2dContext->SetDpi(96.0f, 96.0f);

    hr = m_d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, m_pageContext.put());
    if (FAILED(hr)) {
        return hr;
    }
    m_pageContext->SetDpi(96.0f, 96.0f);

    hr = m_pdfRenderer.Initialize(m_dxgiDevice.get());
    if (FAILED(hr)) {
        return hr;
    }

    return CreateBrushesAndTextFormat();
}

HRESULT Renderer::CreateBrushesAndTextFormat() {
    if (!m_d2dContext || !m_dwriteFactory) {
        return E_UNEXPECTED;
    }

    m_shadowBrush = nullptr;
    m_borderBrush = nullptr;
    m_placeholderBrush = nullptr;
    m_emptyTextBrush = nullptr;
    m_markBrush = nullptr;
    m_selectionFillBrush = nullptr;
    m_selectionBorderBrush = nullptr;
    m_toolbarBgBrush = nullptr;
    m_toolbarBorderBrush = nullptr;
    m_toolbarHoverBrush = nullptr;
    m_toolbarTextBrush = nullptr;
    m_emptyTextFormat = nullptr;
    m_noteEllipsisTrimming = nullptr;
    m_noteTextFormat = nullptr;
    m_toolbarTextFormat = nullptr;
    m_noteTextFormat = nullptr;
    m_noteEllipsisTrimming = nullptr;

    HRESULT hr = m_d2dContext->CreateSolidColorBrush(ShadowColor(m_darkTheme), m_shadowBrush.put());
    if (FAILED(hr)) return hr;

    hr = m_d2dContext->CreateSolidColorBrush(BorderColor(m_darkTheme), m_borderBrush.put());
    if (FAILED(hr)) return hr;

    hr = m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), m_placeholderBrush.put());
    if (FAILED(hr)) return hr;

    hr = m_d2dContext->CreateSolidColorBrush(EmptyTextColor(m_darkTheme), m_emptyTextBrush.put());
    if (FAILED(hr)) return hr;

    hr = m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.92f, 0.23f, 0.30f), m_markBrush.put());
    if (FAILED(hr)) return hr;

    hr = m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(0.12f, 0.53f, 0.90f, 0.18f), m_selectionFillBrush.put());
    if (FAILED(hr)) return hr;

    hr = m_d2dContext->CreateSolidColorBrush(D2D1::ColorF(0.12f, 0.53f, 0.90f, 0.92f), m_selectionBorderBrush.put());
    if (FAILED(hr)) return hr;

    hr = m_d2dContext->CreateSolidColorBrush(
        m_darkTheme ? D2D1::ColorF(0x2D2D30) : D2D1::ColorF(0xFFFFFF),
        m_toolbarBgBrush.put());
    if (FAILED(hr)) return hr;

    hr = m_d2dContext->CreateSolidColorBrush(
        m_darkTheme ? D2D1::ColorF(0x4A4A4F) : D2D1::ColorF(0xD0D0D0),
        m_toolbarBorderBrush.put());
    if (FAILED(hr)) return hr;

    hr = m_d2dContext->CreateSolidColorBrush(
        m_darkTheme ? D2D1::ColorF(0x3E3E42) : D2D1::ColorF(0xEDEDED),
        m_toolbarHoverBrush.put());
    if (FAILED(hr)) return hr;

    hr = m_d2dContext->CreateSolidColorBrush(
        m_darkTheme ? D2D1::ColorF(0xF0F0F0) : D2D1::ColorF(0x222222),
        m_toolbarTextBrush.put());
    if (FAILED(hr)) return hr;

    hr = m_dwriteFactory->CreateTextFormat(
        L"Segoe UI",
        nullptr,
        DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL,
        16.0f,
        L"",
        m_emptyTextFormat.put());
    if (FAILED(hr)) return hr;

    m_emptyTextFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    m_emptyTextFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    hr = m_dwriteFactory->CreateTextFormat(
        L"Segoe UI",
        nullptr,
        DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL,
        12.0f,
        L"",
        m_toolbarTextFormat.put());
    if (FAILED(hr)) return hr;

    m_toolbarTextFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    m_toolbarTextFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    hr = m_dwriteFactory->CreateTextFormat(
        L"Segoe UI",
        nullptr,
        DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL,
        11.5f,
        L"",
        m_noteTextFormat.put());
    if (FAILED(hr)) return hr;

    m_noteTextFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    m_noteTextFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    m_noteTextFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    if (SUCCEEDED(m_dwriteFactory->CreateEllipsisTrimmingSign(m_noteTextFormat.get(), m_noteEllipsisTrimming.put())) &&
        m_noteEllipsisTrimming) {
        DWRITE_TRIMMING trimming{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        m_noteTextFormat->SetTrimming(&trimming, m_noteEllipsisTrimming.get());
    }
    return S_OK;
}

HRESULT Renderer::CreateSwapChainAndTarget(uint32_t widthPx, uint32_t heightPx) {
    if (!m_dxgiDevice || !m_hwnd) {
        return E_UNEXPECTED;
    }

    winrt::com_ptr<IDXGIAdapter> adapter;
    HRESULT hr = m_dxgiDevice->GetAdapter(adapter.put());
    if (FAILED(hr)) return hr;

    winrt::com_ptr<IDXGIFactory2> dxgiFactory;
    hr = adapter->GetParent(__uuidof(IDXGIFactory2), dxgiFactory.put_void());
    if (FAILED(hr)) return hr;

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = widthPx;
    desc.Height = heightPx;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Stereo = FALSE;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_NONE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    desc.Flags = 0;

    m_swapChain = nullptr;
    hr = dxgiFactory->CreateSwapChainForHwnd(
        m_d3dDevice.get(),
        m_hwnd,
        &desc,
        nullptr,
        nullptr,
        m_swapChain.put());
    if (FAILED(hr)) {
        // Fallback to DXGI_SCALING_STRETCH if DXGI_SCALING_NONE is unsupported
        desc.Scaling = DXGI_SCALING_STRETCH;
        hr = dxgiFactory->CreateSwapChainForHwnd(
            m_d3dDevice.get(),
            m_hwnd,
            &desc,
            nullptr,
            nullptr,
            m_swapChain.put());
        if (FAILED(hr)) return hr;
    }

    dxgiFactory->MakeWindowAssociation(m_hwnd, DXGI_MWA_NO_ALT_ENTER);
    return CreateTargetBitmapForSwapChain();
}

HRESULT Renderer::CreateTargetBitmapForSwapChain() {
    if (!m_swapChain || !m_d2dContext) {
        return E_UNEXPECTED;
    }

    winrt::com_ptr<IDXGISurface> backBuffer;
    HRESULT hr = m_swapChain->GetBuffer(0, __uuidof(IDXGISurface), backBuffer.put_void());
    if (FAILED(hr)) return hr;

    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
        96.0f,
        96.0f);

    m_targetBitmap = nullptr;
    hr = m_d2dContext->CreateBitmapFromDxgiSurface(backBuffer.get(), &props, m_targetBitmap.put());
    if (FAILED(hr)) return hr;

    m_d2dContext->SetTarget(m_targetBitmap.get());
    m_d2dContext->SetDpi(96.0f, 96.0f);
    return S_OK;
}

void Renderer::ReleaseDeviceResources() noexcept {
    if (m_d2dContext) {
        m_d2dContext->SetTarget(nullptr);
    }
    if (m_pageContext) {
        m_pageContext->SetTarget(nullptr);
    }

    m_noteEllipsisTrimming = nullptr;
    m_noteTextFormat = nullptr;
    m_toolbarTextFormat = nullptr;
    m_emptyTextFormat = nullptr;
    m_toolbarTextBrush = nullptr;
    m_toolbarHoverBrush = nullptr;
    m_toolbarBorderBrush = nullptr;
    m_toolbarBgBrush = nullptr;
    m_selectionBorderBrush = nullptr;
    m_selectionFillBrush = nullptr;
    m_markBrush = nullptr;
    m_emptyTextBrush = nullptr;
    m_placeholderBrush = nullptr;
    m_borderBrush = nullptr;
    m_shadowBrush = nullptr;
    m_targetBitmap = nullptr;
    m_swapChain = nullptr;
    m_pageContext = nullptr;
    m_d2dContext = nullptr;
    m_d2dDevice = nullptr;
    m_dxgiDevice = nullptr;
    m_d3dContext = nullptr;
    m_d3dDevice = nullptr;
    m_dwriteFactory = nullptr;
    m_d2dFactory = nullptr;
}

HRESULT Renderer::RecreateDeviceAndSwapChain() {
    ClearCache();
    m_pdfRenderer.Reset();
    ReleaseDeviceResources();

    HRESULT hr = CreateDeviceResources();
    if (FAILED(hr)) {
        return hr;
    }
    if (!m_headless && m_hwnd) {
        hr = CreateSwapChainAndTarget(m_viewportWidthPx, m_viewportHeightPx);
        if (FAILED(hr)) {
            return hr;
        }
    }
    return S_OK;
}

HRESULT Renderer::Resize(uint32_t widthPx, uint32_t heightPx) {
    const uint32_t newW = std::max(1u, widthPx);
    const uint32_t newH = std::max(1u, heightPx);
    if (newW == m_viewportWidthPx && newH == m_viewportHeightPx) {
        return S_OK;
    }

    m_viewportWidthPx = newW;
    m_viewportHeightPx = newH;

    if (m_swapChain && m_d2dContext) {
        m_d2dContext->SetTarget(nullptr);
        m_targetBitmap = nullptr;

        HRESULT hr = m_swapChain->ResizeBuffers(
            0,
            m_viewportWidthPx,
            m_viewportHeightPx,
            DXGI_FORMAT_UNKNOWN,
            0);
        if (IsDeviceLostError(hr)) {
            hr = RecreateDeviceAndSwapChain();
            if (FAILED(hr)) return hr;
        } else if (FAILED(hr)) {
            return hr;
        } else {
            hr = CreateTargetBitmapForSwapChain();
            if (FAILED(hr)) return hr;
        }
    }

    UpdateLayout();
    return S_OK;
}

void Renderer::SetDpi(uint32_t dpi) {
    const uint32_t clampedDpi = std::max(96u, dpi);
    if (clampedDpi == m_dpi) {
        return;
    }
    m_dpi = clampedDpi;
    UpdateLayout();
    PurgeStaleResolutionEntries();
}

void Renderer::SetDarkTheme(bool dark) {
    if (m_darkTheme == dark) {
        return;
    }
    m_darkTheme = dark;
    if (m_shadowBrush) m_shadowBrush->SetColor(ShadowColor(m_darkTheme));
    if (m_borderBrush) m_borderBrush->SetColor(BorderColor(m_darkTheme));
    if (m_emptyTextBrush) m_emptyTextBrush->SetColor(EmptyTextColor(m_darkTheme));
    if (m_toolbarBgBrush) m_toolbarBgBrush->SetColor(m_darkTheme ? D2D1::ColorF(0x2D2D30) : D2D1::ColorF(0xFFFFFF));
    if (m_toolbarBorderBrush) m_toolbarBorderBrush->SetColor(m_darkTheme ? D2D1::ColorF(0x4A4A4F) : D2D1::ColorF(0xD0D0D0));
    if (m_toolbarHoverBrush) m_toolbarHoverBrush->SetColor(m_darkTheme ? D2D1::ColorF(0x3E3E42) : D2D1::ColorF(0xEDEDED));
    if (m_toolbarTextBrush) m_toolbarTextBrush->SetColor(m_darkTheme ? D2D1::ColorF(0xF0F0F0) : D2D1::ColorF(0x222222));
}

void Renderer::SetDocument(const PdfDocumentWrapper* document) {
    ClearCache();
    m_document = document;
    m_scrollX = 0.0f;
    m_scrollY = 0.0f;
    UpdateLayout();
}

void Renderer::ClearDocument() {
    ClearCache();
    m_document = nullptr;
    m_pageRects.clear();
    m_contentWidthPx = 0.0f;
    m_contentHeightPx = 0.0f;
    m_scrollX = 0.0f;
    m_scrollY = 0.0f;
    ClearActiveSelection();
    m_selectedMarkId.reset();
}

void Renderer::SetZoomMode(ZoomMode mode) {
    m_zoomMode = mode;
    UpdateLayout();
    PurgeStaleResolutionEntries();
}

void Renderer::SetCustomZoom(float zoom) {
    m_zoomMode = ZoomMode::Custom;
    m_customZoom = std::clamp(zoom, kMinZoom, kMaxZoom);
    UpdateLayout();
    PurgeStaleResolutionEntries();
}

void Renderer::ZoomAtViewportPoint(float newZoom, float cursorXPx, float cursorYPx) {
    const float oldZoom = EffectiveZoom();
    const float clampedZoom = std::clamp(newZoom, kMinZoom, kMaxZoom);
    if (std::abs(clampedZoom - oldZoom) < 0.0001f && m_zoomMode == ZoomMode::Custom) {
        return;
    }

    const float docX = (m_scrollX + cursorXPx) / std::max(oldZoom, 0.01f);
    const float docY = (m_scrollY + cursorYPx) / std::max(oldZoom, 0.01f);

    m_zoomMode = ZoomMode::Custom;
    m_customZoom = clampedZoom;
    UpdateLayout();

    m_scrollX = docX * clampedZoom - cursorXPx;
    m_scrollY = docY * clampedZoom - cursorYPx;
    ClampScroll();
    PurgeStaleResolutionEntries();
}

void Renderer::ZoomIn() {
    const float target = EffectiveZoom() * kZoomStepFactor;
    ZoomAtViewportPoint(
        target,
        static_cast<float>(m_viewportWidthPx) * 0.5f,
        static_cast<float>(m_viewportHeightPx) * 0.5f);
}

void Renderer::ZoomOut() {
    const float target = EffectiveZoom() / kZoomStepFactor;
    ZoomAtViewportPoint(
        target,
        static_cast<float>(m_viewportWidthPx) * 0.5f,
        static_cast<float>(m_viewportHeightPx) * 0.5f);
}

void Renderer::ResetZoom() {
    ZoomAtViewportPoint(
        1.0f,
        static_cast<float>(m_viewportWidthPx) * 0.5f,
        static_cast<float>(m_viewportHeightPx) * 0.5f);
}

float Renderer::ComputeFitZoom(ZoomMode mode) const noexcept {
    if (!m_document || !m_document->IsOpen() || m_document->PageCount() == 0) {
        return 1.0f;
    }

    const float scale = DpiScale();
    const float marginPx = kViewportMarginDip * scale;
    const float availW = std::max(32.0f, static_cast<float>(m_viewportWidthPx) - 2.0f * marginPx);
    const float availH = std::max(32.0f, static_cast<float>(m_viewportHeightPx) - 2.0f * marginPx);

    if (mode == ZoomMode::FitWidth) {
        float maxPageW = 1.0f;
        for (const auto& p : m_document->Pages()) {
            maxPageW = std::max(maxPageW, p.widthDip);
        }
        return std::clamp(availW / (maxPageW * scale), kMinZoom, kMaxZoom);
    }

    if (mode == ZoomMode::FitPage) {
        const uint32_t idx = std::min(CurrentPageIndex(), m_document->PageCount() - 1);
        const PageInfo info = m_document->GetPageInfo(idx);
        const float zw = availW / (std::max(1.0f, info.widthDip) * scale);
        const float zh = availH / (std::max(1.0f, info.heightDip) * scale);
        return std::clamp(std::min(zw, zh), kMinZoom, kMaxZoom);
    }

    return m_customZoom;
}

float Renderer::EffectiveZoom() const noexcept {
    if (m_zoomMode == ZoomMode::Custom) {
        return m_customZoom;
    }
    return ComputeFitZoom(m_zoomMode);
}

void Renderer::UpdateLayout() {
    m_pageRects.clear();
    m_contentWidthPx = 0.0f;
    m_contentHeightPx = 0.0f;

    if (!m_document || !m_document->IsOpen() || m_document->PageCount() == 0) {
        m_scrollX = 0.0f;
        m_scrollY = 0.0f;
        return;
    }

    const float scale = DpiScale();
    const float zoom = EffectiveZoom();
    const float totalScale = scale * zoom;
    const float gapPx = std::round(kPageGapDip * scale);
    const float marginPx = std::round(kViewportMarginDip * scale);

    float maxPageWidthPx = 0.0f;
    for (const auto& page : m_document->Pages()) {
        maxPageWidthPx = std::max(maxPageWidthPx, std::round(page.widthDip * totalScale));
    }

    m_contentWidthPx = std::max(static_cast<float>(m_viewportWidthPx), maxPageWidthPx + 2.0f * marginPx);

    float y = marginPx;
    const auto& pages = m_document->Pages();
    m_pageRects.reserve(pages.size());

    for (size_t i = 0; i < pages.size(); ++i) {
        const float w = std::max(1.0f, std::round(pages[i].widthDip * totalScale));
        const float h = std::max(1.0f, std::round(pages[i].heightDip * totalScale));
        const float x = std::round((m_contentWidthPx - w) * 0.5f);
        m_pageRects.push_back(PageLayoutRect{ x, y, w, h });
        y += h;
        if (i + 1 < pages.size()) {
            y += gapPx;
        }
    }

    m_contentHeightPx = y + marginPx;
    ClampScroll();
}

void Renderer::ClampScroll() noexcept {
    const float maxScrollX = std::max(0.0f, m_contentWidthPx - static_cast<float>(m_viewportWidthPx));
    const float maxScrollY = std::max(0.0f, m_contentHeightPx - static_cast<float>(m_viewportHeightPx));
    m_scrollX = std::clamp(m_scrollX, 0.0f, maxScrollX);
    m_scrollY = std::clamp(m_scrollY, 0.0f, maxScrollY);
}

void Renderer::ScrollBy(float dxPx, float dyPx) {
    m_scrollX += dxPx;
    m_scrollY += dyPx;
    ClampScroll();
}

void Renderer::SetScrollPosition(float xPx, float yPx) {
    m_scrollX = xPx;
    m_scrollY = yPx;
    ClampScroll();
}

void Renderer::ScrollToPage(uint32_t pageIndex) {
    if (m_pageRects.empty()) {
        return;
    }
    const uint32_t clamped = std::min(pageIndex, static_cast<uint32_t>(m_pageRects.size() - 1));
    const float marginPx = std::round(kViewportMarginDip * DpiScale());
    m_scrollY = std::max(0.0f, m_pageRects[clamped].y - marginPx * 0.5f);
    ClampScroll();
}

uint32_t Renderer::CurrentPageIndex() const noexcept {
    if (m_pageRects.empty()) {
        return 0;
    }
    const float viewCenterY = m_scrollY + static_cast<float>(m_viewportHeightPx) * 0.5f;
    uint32_t bestIdx = 0;
    float bestDist = 1e30f;

    for (uint32_t i = 0; i < static_cast<uint32_t>(m_pageRects.size()); ++i) {
        const auto& r = m_pageRects[i];
        if (viewCenterY >= r.y && viewCenterY <= r.y + r.height) {
            return i;
        }
        const float center = r.y + r.height * 0.5f;
        const float dist = std::abs(viewCenterY - center);
        if (dist < bestDist) {
            bestDist = dist;
            bestIdx = i;
        }
    }
    return bestIdx;
}

ScrollMetrics Renderer::GetScrollMetrics() const noexcept {
    return ScrollMetrics{
        m_contentWidthPx,
        m_contentHeightPx,
        static_cast<float>(m_viewportWidthPx),
        static_cast<float>(m_viewportHeightPx),
        m_scrollX,
        m_scrollY
    };
}

void Renderer::SetActiveSelection(const ActiveSelection& selection) noexcept {
    m_activeSelection = selection;
    m_activeSelection.rect = m_activeSelection.rect.Normalized();
}

void Renderer::ClearActiveSelection() noexcept {
    m_activeSelection = ActiveSelection{};
}

bool Renderer::ViewportPointToPageNormalized(
    float viewportXPx,
    float viewportYPx,
    uint32_t& outPageIndex,
    float& outNormX,
    float& outNormY) const noexcept {
    const float docX = viewportXPx + m_scrollX;
    const float docY = viewportYPx + m_scrollY;

    for (uint32_t i = 0; i < static_cast<uint32_t>(m_pageRects.size()); ++i) {
        const auto& r = m_pageRects[i];
        if (docX >= r.x && docX <= r.x + r.width &&
            docY >= r.y && docY <= r.y + r.height &&
            r.width > 0.0f && r.height > 0.0f) {
            outPageIndex = i;
            outNormX = std::clamp((docX - r.x) / r.width, 0.0f, 1.0f);
            outNormY = std::clamp((docY - r.y) / r.height, 0.0f, 1.0f);
            return true;
        }
    }
    return false;
}

bool Renderer::ViewportPointToPageNormalizedClamped(
    float viewportXPx,
    float viewportYPx,
    uint32_t pageIndex,
    float& outNormX,
    float& outNormY) const noexcept {
    if (pageIndex >= m_pageRects.size()) {
        return false;
    }
    const auto& r = m_pageRects[pageIndex];
    if (r.width <= 0.0f || r.height <= 0.0f) {
        return false;
    }
    const float docX = viewportXPx + m_scrollX;
    const float docY = viewportYPx + m_scrollY;
    outNormX = std::clamp((docX - r.x) / r.width, 0.0f, 1.0f);
    outNormY = std::clamp((docY - r.y) / r.height, 0.0f, 1.0f);
    return true;
}

bool Renderer::PageNormalizedToViewportRect(
    uint32_t pageIndex,
    const NormalizedRect& nr,
    D2D1_RECT_F& outRect) const noexcept {
    if (pageIndex >= m_pageRects.size()) {
        return false;
    }
    const auto& r = m_pageRects[pageIndex];
    const NormalizedRect n = nr.Normalized();
    const float drawX = std::round(r.x - m_scrollX);
    const float drawY = std::round(r.y - m_scrollY);
    outRect = D2D1::RectF(
        drawX + n.left * r.width,
        drawY + n.top * r.height,
        drawX + n.right * r.width,
        drawY + n.bottom * r.height);
    return true;
}

void Renderer::RebuildFloatingToolbarLayout() {
    m_toolbarVisible = false;
    m_toolbarButtons.clear();

    if (m_isDraggingSelection || !m_document || !m_document->IsOpen()) {
        return;
    }

    uint32_t targetPage = 0;
    NormalizedRect targetNorm{};
    bool forSelectedMark = false;

    if (m_activeSelection.hasSelection) {
        targetPage = m_activeSelection.pageIndex;
        targetNorm = m_activeSelection.rect;
    } else if (m_selectedMarkId && m_annotations) {
        const PageMark* m = m_annotations->FindMark(*m_selectedMarkId);
        if (!m) {
            return;
        }
        targetPage = m->pageIndex;
        targetNorm = m->rect;
        forSelectedMark = true;
    } else {
        return;
    }

    D2D1_RECT_F anchorRect{};
    if (!PageNormalizedToViewportRect(targetPage, targetNorm, anchorRect)) {
        return;
    }

    const float scale = DpiScale();
    const float padX = std::round(8.0f * scale);
    const float padY = std::round(5.0f * scale);
    const float dotW = std::round(22.0f * scale);
    const float btnH = std::round(26.0f * scale);
    const float gap = std::round(4.0f * scale);
    const float textBtnW = std::round(34.0f * scale);

    struct Spec {
        FloatingAction action;
        bool isDot;
        MarkColor color;
        const wchar_t* label;
        float width;
    };

    std::vector<Spec> specs;
    specs.push_back(Spec{ FloatingAction::HighlightYellow, true, MarkColor{ 255, 235, 59 }, L"", dotW });
    specs.push_back(Spec{ FloatingAction::HighlightGreen, true, MarkColor{ 102, 187, 106 }, L"", dotW });
    specs.push_back(Spec{ FloatingAction::HighlightBlue, true, MarkColor{ 66, 165, 245 }, L"", dotW });
    specs.push_back(Spec{ FloatingAction::HighlightPink, true, MarkColor{ 236, 64, 122 }, L"", dotW });
    specs.push_back(Spec{ FloatingAction::Underline, false, {}, L"U", std::round(26.0f * scale) });
    specs.push_back(Spec{ FloatingAction::Box, false, {}, L"Box", textBtnW });
    specs.push_back(Spec{ FloatingAction::AddNote, false, {}, L"Note", std::round(38.0f * scale) });
    specs.push_back(Spec{ FloatingAction::CopyImage, false, {}, L"Img", textBtnW });
    specs.push_back(Spec{ FloatingAction::CopyText, false, {}, L"Txt", textBtnW });
    if (forSelectedMark) {
        specs.push_back(Spec{ FloatingAction::DeleteMark, false, {}, L"Del", textBtnW });
    }

    float contentW = 0.0f;
    for (size_t i = 0; i < specs.size(); ++i) {
        contentW += specs[i].width;
        if (i + 1 < specs.size()) {
            contentW += gap;
        }
    }

    const float pillW = contentW + 2.0f * padX;
    const float pillH = btnH + 2.0f * padY;
    const float margin = std::round(8.0f * scale);

    float pillX = ((anchorRect.left + anchorRect.right) * 0.5f) - (pillW * 0.5f);
    pillX = std::clamp(
        pillX,
        margin,
        std::max(margin, static_cast<float>(m_viewportWidthPx) - pillW - margin));

    float pillY = anchorRect.top - pillH - margin;
    if (pillY < margin) {
        pillY = anchorRect.bottom + margin;
    }
    pillY = std::clamp(
        pillY,
        margin,
        std::max(margin, static_cast<float>(m_viewportHeightPx) - pillH - margin));

    m_toolbarRect = D2D1::RectF(pillX, pillY, pillX + pillW, pillY + pillH);
    m_toolbarButtons.reserve(specs.size());

    float curX = pillX + padX;
    const float btnY = pillY + padY;
    for (const auto& s : specs) {
        m_toolbarButtons.push_back(FloatingButton{
            D2D1::RectF(curX, btnY, curX + s.width, btnY + btnH),
            s.action,
            s.isDot,
            s.color,
            s.label
        });
        curX += s.width + gap;
    }

    m_toolbarVisible = true;
}

FloatingAction Renderer::HitTestFloatingToolbar(float viewportXPx, float viewportYPx) const noexcept {
    if (!m_toolbarVisible) {
        return FloatingAction::None;
    }
    for (const auto& b : m_toolbarButtons) {
        if (viewportXPx >= b.rect.left && viewportXPx <= b.rect.right &&
            viewportYPx >= b.rect.top && viewportYPx <= b.rect.bottom) {
            return b.action;
        }
    }
    return FloatingAction::None;
}

bool Renderer::UpdateFloatingToolbarHover(float viewportXPx, float viewportYPx) noexcept {
    const FloatingAction next = HitTestFloatingToolbar(viewportXPx, viewportYPx);
    if (next == m_hoveredToolbarAction) {
        return false;
    }
    m_hoveredToolbarAction = next;
    return true;
}

void Renderer::RebuildNoteTargets() {
    m_noteTargets.clear();
    if (!m_document || !m_document->IsOpen() || !m_annotations || m_pageRects.empty()) {
        return;
    }

    const float scale = DpiScale();
    const float viewTop = m_scrollY;
    const float viewBottom = m_scrollY + static_cast<float>(m_viewportHeightPx);
    const float minGutterW = std::round(165.0f * scale);
    const float gutterGap = std::round(12.0f * scale);
    const float rightEdgePad = std::round(10.0f * scale);
    const float maxCardW = std::round(230.0f * scale);
    const float cardH = std::round(52.0f * scale);
    const float cardGap = std::round(8.0f * scale);
    const float pinSize = std::round(18.0f * scale);

    for (uint32_t i = 0; i < static_cast<uint32_t>(m_pageRects.size()); ++i) {
        const auto& r = m_pageRects[i];
        if (r.y + r.height < viewTop || r.y > viewBottom) {
            continue;
        }

        const float drawX = std::round(r.x - m_scrollX);
        const float drawY = std::round(r.y - m_scrollY);
        const float drawW = r.width;
        const float drawH = r.height;
        const float pageRight = drawX + drawW;
        const float availGutter = static_cast<float>(m_viewportWidthPx) - pageRight - gutterGap - rightEdgePad;
        const bool useMarginCards = availGutter >= minGutterW;

        float nextCardY = std::round(8.0f * scale);

        for (const auto& mark : m_annotations->Marks()) {
            if (mark.pageIndex != i || mark.note.empty()) {
                continue;
            }

            if (useMarginCards) {
                const float cardW = std::min(maxCardW, availGutter);
                const float cardX = pageRight + gutterGap;
                const float desiredY = drawY + mark.rect.top * drawH;
                const float cardY = std::max(nextCardY, desiredY);
                nextCardY = cardY + cardH + cardGap;

                m_noteTargets.push_back(NoteHitTarget{
                    mark.id,
                    D2D1::RectF(cardX, cardY, cardX + cardW, cardY + cardH),
                    true
                });
            } else {
                const float mrRight = drawX + mark.rect.right * drawW;
                const float mrTop = drawY + mark.rect.top * drawH;
                const float px = std::clamp(
                    mrRight - pinSize * 0.5f,
                    4.0f,
                    std::max(4.0f, static_cast<float>(m_viewportWidthPx) - pinSize - 4.0f));
                const float py = std::clamp(
                    mrTop - pinSize * 0.5f,
                    4.0f,
                    std::max(4.0f, static_cast<float>(m_viewportHeightPx) - pinSize - 4.0f));

                m_noteTargets.push_back(NoteHitTarget{
                    mark.id,
                    D2D1::RectF(px, py, px + pinSize, py + pinSize),
                    false
                });
            }
        }
    }
}

std::optional<uint64_t> Renderer::HitTestNoteTarget(float viewportXPx, float viewportYPx) const noexcept {
    for (auto it = m_noteTargets.rbegin(); it != m_noteTargets.rend(); ++it) {
        const auto& r = it->rect;
        if (viewportXPx >= r.left && viewportXPx <= r.right &&
            viewportYPx >= r.top && viewportYPx <= r.bottom) {
            return it->markId;
        }
    }
    return std::nullopt;
}

void Renderer::ClearCache() noexcept {
    m_cacheMap.clear();
    m_cacheList.clear();
    m_cacheMemoryBytes = 0;
}

void Renderer::PurgeStaleResolutionEntries() noexcept {
    if (m_pageRects.empty()) {
        ClearCache();
        return;
    }
    for (auto it = m_cacheList.begin(); it != m_cacheList.end();) {
        const uint32_t idx = it->key.pageIndex;
        bool keep = false;
        if (idx < m_pageRects.size()) {
            const uint32_t expectedW = static_cast<uint32_t>(m_pageRects[idx].width);
            const uint32_t expectedH = static_cast<uint32_t>(m_pageRects[idx].height);
            const uint32_t maxEdge = std::min<uint32_t>(
                m_d2dContext ? m_d2dContext->GetMaximumBitmapSize() : kMaxBitmapEdgeCap,
                kMaxBitmapEdgeCap);
            uint32_t cappedW = expectedW;
            uint32_t cappedH = expectedH;
            if (cappedW > maxEdge || cappedH > maxEdge) {
                const float ratio = static_cast<float>(maxEdge) / static_cast<float>(std::max(cappedW, cappedH));
                cappedW = std::max(1u, static_cast<uint32_t>(std::round(cappedW * ratio)));
                cappedH = std::max(1u, static_cast<uint32_t>(std::round(cappedH * ratio)));
            }
            keep = (it->key.widthPx == cappedW && it->key.heightPx == cappedH);
        }
        if (!keep) {
            m_cacheMemoryBytes -= it->byteSize;
            m_cacheMap.erase(it->key);
            it = m_cacheList.erase(it);
        } else {
            ++it;
        }
    }
}

void Renderer::EvictCacheIfNeeded(size_t incomingBytes) {
    while (!m_cacheList.empty() &&
           (m_cacheList.size() >= kMaxCacheEntries ||
            m_cacheMemoryBytes + incomingBytes > kMaxCacheMemoryBytes)) {
        const auto& lru = m_cacheList.back();
        m_cacheMemoryBytes -= lru.byteSize;
        m_cacheMap.erase(lru.key);
        m_cacheList.pop_back();
    }
}

winrt::com_ptr<ID2D1Bitmap1> Renderer::GetOrRenderPageBitmap(
    const PdfDocumentWrapper& doc,
    uint32_t pageIndex,
    uint32_t targetWidthPx,
    uint32_t targetHeightPx,
    HRESULT& outHr) {
    outHr = S_OK;
    if (!m_d2dContext || !m_pageContext || !m_pdfRenderer.IsInitialized()) {
        outHr = E_UNEXPECTED;
        return nullptr;
    }

    const uint32_t maxEdge = std::min<uint32_t>(m_d2dContext->GetMaximumBitmapSize(), kMaxBitmapEdgeCap);
    uint32_t bmpW = std::max(1u, targetWidthPx);
    uint32_t bmpH = std::max(1u, targetHeightPx);
    if (bmpW > maxEdge || bmpH > maxEdge) {
        const float ratio = static_cast<float>(maxEdge) / static_cast<float>(std::max(bmpW, bmpH));
        bmpW = std::max(1u, static_cast<uint32_t>(std::round(bmpW * ratio)));
        bmpH = std::max(1u, static_cast<uint32_t>(std::round(bmpH * ratio)));
    }

    const CacheKey key{ pageIndex, bmpW, bmpH };
    if (auto found = m_cacheMap.find(key); found != m_cacheMap.end()) {
        m_cacheList.splice(m_cacheList.begin(), m_cacheList, found->second);
        return found->second->bitmap;
    }

    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f,
        96.0f);

    winrt::com_ptr<ID2D1Bitmap1> pageBitmap;
    outHr = m_pageContext->CreateBitmap(D2D1::SizeU(bmpW, bmpH), nullptr, 0, &props, pageBitmap.put());
    if (FAILED(outHr)) {
        return nullptr;
    }

    auto page = doc.GetPage(pageIndex);
    if (!page) {
        outHr = E_FAIL;
        return nullptr;
    }

    m_pageContext->SetTarget(pageBitmap.get());
    m_pageContext->SetDpi(96.0f, 96.0f);
    m_pageContext->BeginDraw();
    m_pageContext->SetTransform(D2D1::Matrix3x2F::Identity());
    m_pageContext->Clear(D2D1::ColorF(D2D1::ColorF::White));

    const HRESULT renderHr = m_pdfRenderer.RenderPageToDeviceContext(page, m_pageContext.get(), bmpW, bmpH);
    const HRESULT endHr = m_pageContext->EndDraw();
    m_pageContext->SetTarget(nullptr);
    page.Close();

    if (FAILED(renderHr)) {
        outHr = renderHr;
        return nullptr;
    }
    if (FAILED(endHr)) {
        outHr = endHr;
        return nullptr;
    }

    const size_t byteSize = static_cast<size_t>(bmpW) * static_cast<size_t>(bmpH) * 4ull;
    EvictCacheIfNeeded(byteSize);

    m_cacheList.push_front(CacheEntry{ key, pageBitmap, byteSize });
    m_cacheMap[key] = m_cacheList.begin();
    m_cacheMemoryBytes += byteSize;

    return pageBitmap;
}

HRESULT Renderer::Render() {
    if (m_headless || !m_d2dContext || !m_swapChain) {
        return S_OK;
    }

    for (int attempt = 0; attempt < 2; ++attempt) {
        m_d2dContext->BeginDraw();
        m_d2dContext->SetTransform(D2D1::Matrix3x2F::Identity());
        m_d2dContext->Clear(CanvasColor(m_darkTheme));

        if (!m_document || !m_document->IsOpen() || m_pageRects.empty()) {
            if (m_emptyTextFormat && m_emptyTextBrush) {
                const wchar_t* hint = L"Drop a PDF here or press Ctrl+O to open";
                const D2D1_RECT_F rect = D2D1::RectF(
                    24.0f,
                    0.0f,
                    std::max(24.0f, static_cast<float>(m_viewportWidthPx) - 24.0f),
                    static_cast<float>(m_viewportHeightPx));
                m_d2dContext->DrawTextW(
                    hint,
                    static_cast<UINT32>(wcslen(hint)),
                    m_emptyTextFormat.get(),
                    rect,
                    m_emptyTextBrush.get());
            }
        } else {
            const float viewTop = m_scrollY;
            const float viewBottom = m_scrollY + static_cast<float>(m_viewportHeightPx);
            const float shadowOffset = std::round(kShadowOffsetDip * DpiScale());

            for (uint32_t i = 0; i < static_cast<uint32_t>(m_pageRects.size()); ++i) {
                const auto& r = m_pageRects[i];
                if (r.y + r.height < viewTop || r.y > viewBottom) {
                    continue;
                }

                const float drawX = std::round(r.x - m_scrollX);
                const float drawY = std::round(r.y - m_scrollY);
                const float drawW = r.width;
                const float drawH = r.height;

                const D2D1_RECT_F shadowRect = D2D1::RectF(
                    drawX + shadowOffset,
                    drawY + shadowOffset,
                    drawX + drawW + shadowOffset,
                    drawY + drawH + shadowOffset);
                if (m_shadowBrush) {
                    m_d2dContext->FillRectangle(shadowRect, m_shadowBrush.get());
                }

                const D2D1_RECT_F pageRect = D2D1::RectF(drawX, drawY, drawX + drawW, drawY + drawH);

                HRESULT pageHr = S_OK;
                auto bmp = GetOrRenderPageBitmap(
                    *m_document,
                    i,
                    static_cast<uint32_t>(drawW),
                    static_cast<uint32_t>(drawH),
                    pageHr);

                if (bmp) {
                    m_d2dContext->DrawBitmap(
                        bmp.get(),
                        pageRect,
                        1.0f,
                        D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                } else if (m_placeholderBrush) {
                    m_d2dContext->FillRectangle(pageRect, m_placeholderBrush.get());
                    if (IsDeviceLostError(pageHr)) {
                        // Cancel current frame and recover device below
                        (void)m_d2dContext->EndDraw();
                        const HRESULT recHr = RecreateDeviceAndSwapChain();
                        if (FAILED(recHr)) return recHr;
                        continue;
                    }
                }

                if (m_annotations && m_markBrush) {
                    const float strokeW = std::max(1.5f, 2.2f * DpiScale());
                    for (const auto& mark : m_annotations->Marks()) {
                        if (mark.pageIndex != i) {
                            continue;
                        }
                        const D2D1_RECT_F mr = D2D1::RectF(
                            drawX + mark.rect.left * drawW,
                            drawY + mark.rect.top * drawH,
                            drawX + mark.rect.right * drawW,
                            drawY + mark.rect.bottom * drawH);
                        const float cr = static_cast<float>(mark.color.r) / 255.0f;
                        const float cg = static_cast<float>(mark.color.g) / 255.0f;
                        const float cb = static_cast<float>(mark.color.b) / 255.0f;

                        if (mark.style == MarkStyle::Highlight) {
                            m_markBrush->SetColor(D2D1::ColorF(cr, cg, cb, 0.30f));
                            m_d2dContext->FillRectangle(mr, m_markBrush.get());
                        } else if (mark.style == MarkStyle::Underline) {
                            m_markBrush->SetColor(D2D1::ColorF(cr, cg, cb, 0.92f));
                            m_d2dContext->DrawLine(
                                D2D1::Point2F(mr.left, mr.bottom),
                                D2D1::Point2F(mr.right, mr.bottom),
                                m_markBrush.get(),
                                strokeW);
                        } else if (mark.style == MarkStyle::Box) {
                            m_markBrush->SetColor(D2D1::ColorF(cr, cg, cb, 0.08f));
                            m_d2dContext->FillRectangle(mr, m_markBrush.get());
                            m_markBrush->SetColor(D2D1::ColorF(cr, cg, cb, 0.92f));
                            m_d2dContext->DrawRectangle(mr, m_markBrush.get(), strokeW);
                        }

                        if (m_selectedMarkId && *m_selectedMarkId == mark.id && m_selectionBorderBrush) {
                            m_d2dContext->DrawRectangle(mr, m_selectionBorderBrush.get(), 1.5f);
                        }
                    }
                }

                if (m_activeSelection.hasSelection && m_activeSelection.pageIndex == i) {
                    const D2D1_RECT_F sr = D2D1::RectF(
                        drawX + m_activeSelection.rect.left * drawW,
                        drawY + m_activeSelection.rect.top * drawH,
                        drawX + m_activeSelection.rect.right * drawW,
                        drawY + m_activeSelection.rect.bottom * drawH);
                    if (m_selectionFillBrush) {
                        m_d2dContext->FillRectangle(sr, m_selectionFillBrush.get());
                    }
                    if (m_selectionBorderBrush) {
                        m_d2dContext->DrawRectangle(sr, m_selectionBorderBrush.get(), 1.5f);
                    }
                }

                if (m_borderBrush) {
                    m_d2dContext->DrawRectangle(pageRect, m_borderBrush.get(), 1.0f);
                }
            }

            RebuildNoteTargets();
            if (!m_noteTargets.empty() && m_toolbarBgBrush && m_toolbarBorderBrush) {
                const float scale = DpiScale();
                const float cardRadius = std::round(6.0f * scale);
                const float accentW = std::round(4.0f * scale);
                const float textPad = std::round(8.0f * scale);

                for (const auto& target : m_noteTargets) {
                    const PageMark* mark = m_annotations ? m_annotations->FindMark(target.markId) : nullptr;
                    if (!mark) {
                        continue;
                    }

                    const float cr = static_cast<float>(mark->color.r) / 255.0f;
                    const float cg = static_cast<float>(mark->color.g) / 255.0f;
                    const float cb = static_cast<float>(mark->color.b) / 255.0f;

                    if (target.isMarginCard) {
                        if (mark->pageIndex < m_pageRects.size() && m_markBrush) {
                            const auto& pr = m_pageRects[mark->pageIndex];
                            const float anchorX = std::round(pr.x - m_scrollX) + mark->rect.right * pr.width;
                            const float anchorY = std::round(pr.y - m_scrollY) +
                                                  ((mark->rect.top + mark->rect.bottom) * 0.5f) * pr.height;
                            const float cardMidY = (target.rect.top + target.rect.bottom) * 0.5f;
                            m_markBrush->SetColor(D2D1::ColorF(cr, cg, cb, 0.55f));
                            m_d2dContext->DrawLine(
                                D2D1::Point2F(anchorX, anchorY),
                                D2D1::Point2F(target.rect.left, cardMidY),
                                m_markBrush.get(),
                                1.0f);
                        }

                        const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(target.rect, cardRadius, cardRadius);
                        m_d2dContext->FillRoundedRectangle(rr, m_toolbarBgBrush.get());

                        if (m_markBrush) {
                            m_markBrush->SetColor(D2D1::ColorF(cr, cg, cb, 0.95f));
                            m_d2dContext->FillRectangle(
                                D2D1::RectF(target.rect.left, target.rect.top + 2.0f, target.rect.left + accentW, target.rect.bottom - 2.0f),
                                m_markBrush.get());
                        }

                        ID2D1Brush* borderBrush = (m_selectedMarkId && *m_selectedMarkId == mark->id && m_selectionBorderBrush)
                            ? static_cast<ID2D1Brush*>(m_selectionBorderBrush.get())
                            : static_cast<ID2D1Brush*>(m_toolbarBorderBrush.get());
                        m_d2dContext->DrawRoundedRectangle(rr, borderBrush, 1.0f);

                        if (m_noteTextFormat && m_toolbarTextBrush) {
                            const D2D1_RECT_F textRect = D2D1::RectF(
                                target.rect.left + accentW + textPad,
                                target.rect.top + std::round(5.0f * scale),
                                target.rect.right - textPad,
                                target.rect.bottom - std::round(5.0f * scale));
                            m_d2dContext->DrawTextW(
                                mark->note.c_str(),
                                static_cast<UINT32>(mark->note.size()),
                                m_noteTextFormat.get(),
                                textRect,
                                m_toolbarTextBrush.get());
                        }
                    } else {
                        const D2D1_ROUNDED_RECT pin = D2D1::RoundedRect(
                            target.rect,
                            std::round(4.0f * scale),
                            std::round(4.0f * scale));
                        if (m_markBrush) {
                            m_markBrush->SetColor(D2D1::ColorF(cr, cg, cb, 0.95f));
                            m_d2dContext->FillRoundedRectangle(pin, m_markBrush.get());
                        }
                        m_d2dContext->DrawRoundedRectangle(pin, m_toolbarBorderBrush.get(), 1.0f);
                        if (m_toolbarTextFormat && m_toolbarTextBrush) {
                            m_d2dContext->DrawTextW(L"N", 1, m_toolbarTextFormat.get(), target.rect, m_toolbarTextBrush.get());
                        }
                    }
                }
            }

            RebuildFloatingToolbarLayout();
            if (m_toolbarVisible && m_toolbarBgBrush && m_toolbarBorderBrush) {
                const float scale = DpiScale();
                const float radius = std::round(8.0f * scale);
                const float shadowOff = std::round(2.0f * scale);
                if (m_shadowBrush) {
                    const D2D1_ROUNDED_RECT shadowPill = D2D1::RoundedRect(
                        D2D1::RectF(
                            m_toolbarRect.left + shadowOff,
                            m_toolbarRect.top + shadowOff,
                            m_toolbarRect.right + shadowOff,
                            m_toolbarRect.bottom + shadowOff),
                        radius,
                        radius);
                    m_d2dContext->FillRoundedRectangle(shadowPill, m_shadowBrush.get());
                }

                const D2D1_ROUNDED_RECT pill = D2D1::RoundedRect(m_toolbarRect, radius, radius);
                m_d2dContext->FillRoundedRectangle(pill, m_toolbarBgBrush.get());
                m_d2dContext->DrawRoundedRectangle(pill, m_toolbarBorderBrush.get(), 1.0f);

                for (const auto& btn : m_toolbarButtons) {
                    if (btn.action == m_hoveredToolbarAction && m_toolbarHoverBrush) {
                        const D2D1_ROUNDED_RECT hRect = D2D1::RoundedRect(
                            btn.rect,
                            std::round(5.0f * scale),
                            std::round(5.0f * scale));
                        m_d2dContext->FillRoundedRectangle(hRect, m_toolbarHoverBrush.get());
                    }

                    if (btn.isColorDot && m_markBrush) {
                        const float cx = (btn.rect.left + btn.rect.right) * 0.5f;
                        const float cy = (btn.rect.top + btn.rect.bottom) * 0.5f;
                        const float r = std::round(6.5f * scale);
                        m_markBrush->SetColor(D2D1::ColorF(
                            static_cast<float>(btn.dotColor.r) / 255.0f,
                            static_cast<float>(btn.dotColor.g) / 255.0f,
                            static_cast<float>(btn.dotColor.b) / 255.0f,
                            1.0f));
                        m_d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), m_markBrush.get());
                        m_d2dContext->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), m_toolbarBorderBrush.get(), 1.0f);
                    } else if (m_toolbarTextFormat && m_toolbarTextBrush) {
                        m_d2dContext->DrawTextW(
                            btn.label,
                            static_cast<UINT32>(wcslen(btn.label)),
                            m_toolbarTextFormat.get(),
                            btn.rect,
                            m_toolbarTextBrush.get());
                    }
                }
            }
        }

        const HRESULT endHr = m_d2dContext->EndDraw();
        if (IsDeviceLostError(endHr)) {
            const HRESULT recHr = RecreateDeviceAndSwapChain();
            if (FAILED(recHr)) return recHr;
            continue;
        }
        if (FAILED(endHr)) {
            return endHr;
        }

        const HRESULT presentHr = m_swapChain->Present(1, 0);
        if (IsDeviceLostError(presentHr)) {
            const HRESULT recHr = RecreateDeviceAndSwapChain();
            if (FAILED(recHr)) return recHr;
            continue;
        }
        return presentHr;
    }

    return DXGI_ERROR_DEVICE_REMOVED;
}

HRESULT Renderer::RenderPageToBgraBuffer(
    const PdfDocumentWrapper& doc,
    uint32_t pageIndex,
    uint32_t widthPx,
    uint32_t heightPx,
    std::vector<uint8_t>& outBgra) {
    if (!doc.IsOpen() || pageIndex >= doc.PageCount() || widthPx == 0 || heightPx == 0) {
        return E_INVALIDARG;
    }
    if (!m_d2dContext) {
        return E_UNEXPECTED;
    }

    HRESULT renderHr = S_OK;
    auto gpuBitmap = GetOrRenderPageBitmap(doc, pageIndex, widthPx, heightPx, renderHr);
    if (!gpuBitmap) {
        return FAILED(renderHr) ? renderHr : E_FAIL;
    }

    const D2D1_SIZE_U bmpSize = gpuBitmap->GetPixelSize();
    const D2D1_BITMAP_PROPERTIES1 stagingProps = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f,
        96.0f);

    winrt::com_ptr<ID2D1Bitmap1> stagingBitmap;
    HRESULT hr = m_d2dContext->CreateBitmap(bmpSize, nullptr, 0, &stagingProps, stagingBitmap.put());
    if (FAILED(hr)) {
        return hr;
    }

    hr = stagingBitmap->CopyFromBitmap(nullptr, gpuBitmap.get(), nullptr);
    if (FAILED(hr)) {
        return hr;
    }

    D2D1_MAPPED_RECT mapped{};
    hr = stagingBitmap->Map(D2D1_MAP_OPTIONS_READ, &mapped);
    if (FAILED(hr)) {
        return hr;
    }

    const size_t rowBytes = static_cast<size_t>(bmpSize.width) * 4ull;
    outBgra.resize(rowBytes * static_cast<size_t>(bmpSize.height));

    for (uint32_t y = 0; y < bmpSize.height; ++y) {
        const uint8_t* srcRow = mapped.bits + static_cast<size_t>(y) * mapped.pitch;
        uint8_t* dstRow = outBgra.data() + static_cast<size_t>(y) * rowBytes;
        std::memcpy(dstRow, srcRow, rowBytes);
    }

    stagingBitmap->Unmap();
    return S_OK;
}

HRESULT Renderer::CaptureRegionPayload(
    const PdfDocumentWrapper& doc,
    uint32_t pageIndex,
    const NormalizedRect& region,
    float scaleFactor,
    bool encodePng,
    RegionContextPayload& outPayload) {
    if (!doc.IsOpen() || pageIndex >= doc.PageCount()) {
        return E_INVALIDARG;
    }

    const NormalizedRect nr = region.Normalized();
    if (nr.Width() <= 0.0f || nr.Height() <= 0.0f) {
        return E_INVALIDARG;
    }

    const PageInfo info = doc.GetPageInfo(pageIndex);
    const float clampedScale = std::clamp(scaleFactor, 1.0f, 3.0f);
    uint32_t fullW = std::max(1u, static_cast<uint32_t>(std::round(info.widthDip * clampedScale)));
    uint32_t fullH = std::max(1u, static_cast<uint32_t>(std::round(info.heightDip * clampedScale)));

    if (fullW > kMaxBitmapEdgeCap || fullH > kMaxBitmapEdgeCap) {
        const float ratio = static_cast<float>(kMaxBitmapEdgeCap) / static_cast<float>(std::max(fullW, fullH));
        fullW = std::max(1u, static_cast<uint32_t>(std::round(fullW * ratio)));
        fullH = std::max(1u, static_cast<uint32_t>(std::round(fullH * ratio)));
    }

    std::vector<uint8_t> fullBgra;
    HRESULT hr = RenderPageToBgraBuffer(doc, pageIndex, fullW, fullH, fullBgra);
    if (FAILED(hr)) {
        return hr;
    }

    const uint32_t x0 = std::min(fullW - 1, static_cast<uint32_t>(std::floor(nr.left * fullW)));
    const uint32_t y0 = std::min(fullH - 1, static_cast<uint32_t>(std::floor(nr.top * fullH)));
    const uint32_t x1 = std::clamp(static_cast<uint32_t>(std::ceil(nr.right * fullW)), x0 + 1, fullW);
    const uint32_t y1 = std::clamp(static_cast<uint32_t>(std::ceil(nr.bottom * fullH)), y0 + 1, fullH);
    const uint32_t cropW = x1 - x0;
    const uint32_t cropH = y1 - y0;

    outPayload = RegionContextPayload{};
    outPayload.filePath = doc.FilePath();
    outPayload.pageIndex = pageIndex;
    outPayload.rect = nr;
    outPayload.widthPx = cropW;
    outPayload.heightPx = cropH;
    outPayload.bgraPixels.resize(static_cast<size_t>(cropW) * static_cast<size_t>(cropH) * 4ull);

    const size_t fullStride = static_cast<size_t>(fullW) * 4ull;
    const size_t cropStride = static_cast<size_t>(cropW) * 4ull;
    for (uint32_t row = 0; row < cropH; ++row) {
        const uint8_t* src = fullBgra.data() + static_cast<size_t>(y0 + row) * fullStride + static_cast<size_t>(x0) * 4ull;
        uint8_t* dst = outPayload.bgraPixels.data() + static_cast<size_t>(row) * cropStride;
        std::memcpy(dst, src, cropStride);
    }

    if (encodePng) {
        hr = EncodeBgraToPng(cropW, cropH, outPayload.bgraPixels, outPayload.pngBytes);
        if (FAILED(hr)) {
            return hr;
        }
    }

    return S_OK;
}

HRESULT Renderer::EncodeBgraToPng(
    uint32_t widthPx,
    uint32_t heightPx,
    const std::vector<uint8_t>& bgra,
    std::vector<uint8_t>& outPng) {
    if (widthPx == 0 || heightPx == 0 ||
        bgra.size() < static_cast<size_t>(widthPx) * static_cast<size_t>(heightPx) * 4ull) {
        return E_INVALIDARG;
    }

    winrt::com_ptr<IWICImagingFactory> wic;
    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory,
        nullptr,
        CLSCTX_INPROC_SERVER,
        __uuidof(IWICImagingFactory),
        wic.put_void());
    if (FAILED(hr) || !wic) {
        return FAILED(hr) ? hr : E_FAIL;
    }

    winrt::com_ptr<IStream> memStream;
    hr = CreateStreamOnHGlobal(nullptr, TRUE, memStream.put());
    if (FAILED(hr) || !memStream) {
        return FAILED(hr) ? hr : E_FAIL;
    }

    winrt::com_ptr<IWICBitmapEncoder> encoder;
    hr = wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put());
    if (FAILED(hr)) return hr;

    hr = encoder->Initialize(memStream.get(), WICBitmapEncoderNoCache);
    if (FAILED(hr)) return hr;

    winrt::com_ptr<IWICBitmapFrameEncode> frame;
    hr = encoder->CreateNewFrame(frame.put(), nullptr);
    if (FAILED(hr)) return hr;

    hr = frame->Initialize(nullptr);
    if (FAILED(hr)) return hr;

    hr = frame->SetSize(widthPx, heightPx);
    if (FAILED(hr)) return hr;

    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    hr = frame->SetPixelFormat(&format);
    if (FAILED(hr)) return hr;

    const UINT stride = widthPx * 4u;
    const UINT bufferSize = stride * heightPx;
    hr = frame->WritePixels(
        heightPx,
        stride,
        bufferSize,
        const_cast<BYTE*>(bgra.data()));
    if (FAILED(hr)) return hr;

    hr = frame->Commit();
    if (FAILED(hr)) return hr;

    hr = encoder->Commit();
    if (FAILED(hr)) return hr;

    STATSTG stat{};
    hr = memStream->Stat(&stat, STATFLAG_NONAME);
    if (FAILED(hr)) return hr;

    const size_t totalBytes = static_cast<size_t>(stat.cbSize.QuadPart);
    outPng.resize(totalBytes);

    LARGE_INTEGER zero{};
    hr = memStream->Seek(zero, STREAM_SEEK_SET, nullptr);
    if (FAILED(hr)) return hr;

    ULONG bytesRead = 0;
    hr = memStream->Read(outPng.data(), static_cast<ULONG>(totalBytes), &bytesRead);
    if (FAILED(hr)) return hr;

    outPng.resize(bytesRead);
    return S_OK;
}

bool Renderer::IsDeviceLostError(HRESULT hr) noexcept {
    return hr == DXGI_ERROR_DEVICE_REMOVED ||
           hr == DXGI_ERROR_DEVICE_RESET ||
           hr == D2DERR_RECREATE_TARGET;
}

} // namespace reader
