#include "pdf_document.h"

#include <filesystem>
#include <thread>

#pragma warning(push)
#pragma warning(disable : 4244)
#include <windows.data.pdf.interop.h>
#pragma warning(pop)

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.h>

namespace reader {

namespace {

struct ScopedMtaApartment {
    ScopedMtaApartment() {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    }
    ~ScopedMtaApartment() {
        winrt::uninit_apartment();
    }
    ScopedMtaApartment(const ScopedMtaApartment&) = delete;
    ScopedMtaApartment& operator=(const ScopedMtaApartment&) = delete;
};

std::wstring FormatHResultMessage(HRESULT hr) {
    wchar_t* buffer = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD len = FormatMessageW(
        flags,
        nullptr,
        static_cast<DWORD>(hr),
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPWSTR>(&buffer),
        0,
        nullptr);
    std::wstring result;
    if (len > 0 && buffer != nullptr) {
        result.assign(buffer, len);
        while (!result.empty() && (result.back() == L'\r' || result.back() == L'\n' || result.back() == L' ')) {
            result.pop_back();
        }
        LocalFree(buffer);
    }
    return result;
}

PdfLoadResult MapHResultToLoadResult(HRESULT hr, const std::wstring& contextMsg) {
    PdfLoadResult res;
    res.ok = false;
    res.hr = hr;

    if (hr == HRESULT_FROM_WIN32(ERROR_WRONG_PASSWORD)) {
        res.errorKind = PdfErrorKind::PasswordRequired;
        res.errorMessage = L"This PDF is password-protected or the password is incorrect.";
    } else if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ||
               hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) {
        res.errorKind = PdfErrorKind::FileNotFound;
        res.errorMessage = L"The specified PDF file could not be found.";
    } else if (hr == E_ACCESSDENIED || hr == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)) {
        res.errorKind = PdfErrorKind::AccessDenied;
        res.errorMessage = L"Access was denied while opening the PDF file.";
    } else {
        res.errorKind = PdfErrorKind::CorruptOrUnsupported;
        const std::wstring sysMsg = FormatHResultMessage(hr);
        res.errorMessage = contextMsg;
        if (!sysMsg.empty()) {
            res.errorMessage += L" (" + sysMsg + L")";
        }
    }
    return res;
}

std::wstring ResolveAbsolutePath(const std::wstring& filePath) {
    if (filePath.empty()) {
        return {};
    }
    DWORD required = GetFullPathNameW(filePath.c_str(), 0, nullptr, nullptr);
    if (required == 0) {
        return filePath;
    }
    std::wstring buffer(required, L'\0');
    DWORD written = GetFullPathNameW(filePath.c_str(), required, buffer.data(), nullptr);
    if (written == 0 || written >= required) {
        return filePath;
    }
    buffer.resize(written);
    return buffer;
}

} // namespace

PdfLoadResult PdfDocumentWrapper::Open(const std::wstring& filePath, const std::wstring& password) {
    PdfLoadResult result;
    if (filePath.empty()) {
        result.errorKind = PdfErrorKind::FileNotFound;
        result.errorMessage = L"No file path was provided.";
        result.hr = E_INVALIDARG;
        return result;
    }

    const std::wstring absPath = ResolveAbsolutePath(filePath);
    const DWORD attrs = GetFileAttributesW(absPath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        const DWORD lastErr = GetLastError();
        return MapHResultToLoadResult(HRESULT_FROM_WIN32(lastErr), L"Could not access the PDF file.");
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        result.errorKind = PdfErrorKind::FileNotFound;
        result.errorMessage = L"The specified path is a directory, not a PDF file.";
        result.hr = HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
        return result;
    }

    winrt::Windows::Data::Pdf::PdfDocument loadedDoc{ nullptr };
    std::vector<PageInfo> loadedPages;

    // Run WinRT async file loading on a short-lived MTA thread so calling .get()
    // never triggers WINRT_ASSERT(!is_sta_thread()) or deadlocks the UI STA thread.
    std::thread loaderThread([&]() {
        try {
            ScopedMtaApartment mta;

            auto file = winrt::Windows::Storage::StorageFile::GetFileFromPathAsync(absPath).get();
            if (!file) {
                result.errorKind = PdfErrorKind::FileNotFound;
                result.errorMessage = L"Could not open the PDF file.";
                result.hr = HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
                return;
            }

            if (password.empty()) {
                loadedDoc = winrt::Windows::Data::Pdf::PdfDocument::LoadFromFileAsync(file).get();
            } else {
                loadedDoc = winrt::Windows::Data::Pdf::PdfDocument::LoadFromFileAsync(file, password).get();
            }

            if (!loadedDoc) {
                result.errorKind = PdfErrorKind::CorruptOrUnsupported;
                result.errorMessage = L"The file could not be parsed as a valid PDF document.";
                result.hr = E_FAIL;
                return;
            }

            const uint32_t count = loadedDoc.PageCount();
            if (count == 0) {
                result.errorKind = PdfErrorKind::CorruptOrUnsupported;
                result.errorMessage = L"The PDF document contains no pages.";
                result.hr = E_FAIL;
                return;
            }

            loadedPages.reserve(count);
            for (uint32_t i = 0; i < count; ++i) {
                auto page = loadedDoc.GetPage(i);
                const auto size = page.Size();
                loadedPages.push_back(PageInfo{ size.Width, size.Height });
                page.Close();
            }

            result.ok = true;
            result.errorKind = PdfErrorKind::None;
            result.hr = S_OK;
        } catch (const winrt::hresult_error& ex) {
            result = MapHResultToLoadResult(ex.code(), L"Failed to load PDF document.");
        } catch (...) {
            result.ok = false;
            result.errorKind = PdfErrorKind::Unknown;
            result.errorMessage = L"An unexpected error occurred while opening the PDF document.";
            result.hr = E_FAIL;
        }
    });

    loaderThread.join();

    if (!result.ok) {
        return result;
    }

    m_document = std::move(loadedDoc);
    m_pages = std::move(loadedPages);
    m_filePath = absPath;
    m_fileName = std::filesystem::path(absPath).filename().wstring();
    return result;
}

void PdfDocumentWrapper::Close() noexcept {
    m_document = nullptr;
    m_pages.clear();
    m_filePath.clear();
    m_fileName.clear();
}

PageInfo PdfDocumentWrapper::GetPageInfo(uint32_t pageIndex) const {
    if (pageIndex >= m_pages.size()) {
        return {};
    }
    return m_pages[pageIndex];
}

winrt::Windows::Data::Pdf::PdfPage PdfDocumentWrapper::GetPage(uint32_t pageIndex) const {
    if (!m_document || pageIndex >= m_pages.size()) {
        return nullptr;
    }
    return m_document.GetPage(pageIndex);
}

PdfNativeRenderer::PdfNativeRenderer() = default;
PdfNativeRenderer::~PdfNativeRenderer() = default;

HRESULT PdfNativeRenderer::Initialize(IDXGIDevice* dxgiDevice) noexcept {
    if (!dxgiDevice) {
        return E_INVALIDARG;
    }
    m_nativeRenderer = nullptr;
    return PdfCreateRenderer(dxgiDevice, m_nativeRenderer.put());
}

void PdfNativeRenderer::Reset() noexcept {
    m_nativeRenderer = nullptr;
}

HRESULT PdfNativeRenderer::RenderPageToDeviceContext(
    const winrt::Windows::Data::Pdf::PdfPage& page,
    ID2D1DeviceContext* context,
    uint32_t destWidthPx,
    uint32_t destHeightPx) const noexcept {
    if (!m_nativeRenderer || !page || !context || destWidthPx == 0 || destHeightPx == 0) {
        return E_INVALIDARG;
    }

    PDF_RENDER_PARAMS params{};
    params.SourceRect = D2D_RECT_F{ 0.0f, 0.0f, 0.0f, 0.0f };
    params.DestinationWidth = destWidthPx;
    params.DestinationHeight = destHeightPx;
    params.BackgroundColor = D2D_COLOR_F{ 1.0f, 1.0f, 1.0f, 1.0f };
    params.IgnoreHighContrast = TRUE;

    auto unknown = page.as<IUnknown>();
    return m_nativeRenderer->RenderPageToDeviceContext(unknown.get(), context, &params);
}

} // namespace reader
