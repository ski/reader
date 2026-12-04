#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <d2d1_1.h>
#include <dxgi.h>
#include <windows.h>

#include <winrt/Windows.Data.Pdf.h>
#include <winrt/base.h>

struct IPdfRendererNative;

namespace reader {

enum class PdfErrorKind {
    None,
    FileNotFound,
    AccessDenied,
    PasswordRequired,
    CorruptOrUnsupported,
    Unknown
};

struct PdfLoadResult {
    bool ok = false;
    PdfErrorKind errorKind = PdfErrorKind::None;
    std::wstring errorMessage;
    HRESULT hr = S_OK;
};

struct PageInfo {
    float widthDip = 0.0f;
    float heightDip = 0.0f;
};

class PdfDocumentWrapper {
public:
    PdfDocumentWrapper() = default;
    ~PdfDocumentWrapper() = default;

    PdfDocumentWrapper(const PdfDocumentWrapper&) = delete;
    PdfDocumentWrapper& operator=(const PdfDocumentWrapper&) = delete;
    PdfDocumentWrapper(PdfDocumentWrapper&&) noexcept = default;
    PdfDocumentWrapper& operator=(PdfDocumentWrapper&&) noexcept = default;

    PdfLoadResult Open(const std::wstring& filePath, const std::wstring& password = {});
    void Close() noexcept;

    bool IsOpen() const noexcept { return static_cast<bool>(m_document); }
    uint32_t PageCount() const noexcept { return static_cast<uint32_t>(m_pages.size()); }
    const std::wstring& FilePath() const noexcept { return m_filePath; }
    const std::wstring& FileName() const noexcept { return m_fileName; }
    const std::vector<PageInfo>& Pages() const noexcept { return m_pages; }

    PageInfo GetPageInfo(uint32_t pageIndex) const;
    winrt::Windows::Data::Pdf::PdfPage GetPage(uint32_t pageIndex) const;

private:
    winrt::Windows::Data::Pdf::PdfDocument m_document{ nullptr };
    std::wstring m_filePath;
    std::wstring m_fileName;
    std::vector<PageInfo> m_pages;
};

class PdfNativeRenderer {
public:
    PdfNativeRenderer();
    ~PdfNativeRenderer();

    PdfNativeRenderer(const PdfNativeRenderer&) = delete;
    PdfNativeRenderer& operator=(const PdfNativeRenderer&) = delete;

    HRESULT Initialize(IDXGIDevice* dxgiDevice) noexcept;
    void Reset() noexcept;
    bool IsInitialized() const noexcept { return static_cast<bool>(m_nativeRenderer); }

    HRESULT RenderPageToDeviceContext(
        const winrt::Windows::Data::Pdf::PdfPage& page,
        ID2D1DeviceContext* context,
        uint32_t destWidthPx,
        uint32_t destHeightPx) const noexcept;

private:
    winrt::com_ptr<::IPdfRendererNative> m_nativeRenderer;
};

} // namespace reader
