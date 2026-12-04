#include "ocr_service.h"

#include <algorithm>
#include <thread>

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Security.Cryptography.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/base.h>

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

} // namespace

OcrResultData OcrService::RecognizeBgraBuffer(
    uint32_t widthPx,
    uint32_t heightPx,
    const std::vector<uint8_t>& bgra) const {
    OcrResultData out;
    if (widthPx == 0 || heightPx == 0 ||
        bgra.size() < static_cast<size_t>(widthPx) * static_cast<size_t>(heightPx) * 4ull) {
        return out;
    }

    std::thread ocrThread([&]() {
        try {
            ScopedMtaApartment mta;

            auto engine = winrt::Windows::Media::Ocr::OcrEngine::TryCreateFromUserProfileLanguages();
            if (!engine) {
                winrt::Windows::Globalization::Language enUs(L"en-US");
                if (winrt::Windows::Media::Ocr::OcrEngine::IsLanguageSupported(enUs)) {
                    engine = winrt::Windows::Media::Ocr::OcrEngine::TryCreateFromLanguage(enUs);
                }
            }
            if (!engine) {
                return;
            }

            const winrt::array_view<const uint8_t> view(
                bgra.data(),
                bgra.data() + static_cast<size_t>(widthPx) * static_cast<size_t>(heightPx) * 4ull);
            auto ibuf = winrt::Windows::Security::Cryptography::CryptographicBuffer::CreateFromByteArray(view);
            auto softBmp = winrt::Windows::Graphics::Imaging::SoftwareBitmap::CreateCopyFromBuffer(
                ibuf,
                winrt::Windows::Graphics::Imaging::BitmapPixelFormat::Bgra8,
                static_cast<int32_t>(widthPx),
                static_cast<int32_t>(heightPx),
                winrt::Windows::Graphics::Imaging::BitmapAlphaMode::Premultiplied);

            auto ocrResult = engine.RecognizeAsync(softBmp).get();
            if (!ocrResult) {
                return;
            }

            const float fw = static_cast<float>(widthPx);
            const float fh = static_cast<float>(heightPx);
            std::wstring fullText;
            const auto lines = ocrResult.Lines();
            for (uint32_t li = 0; li < lines.Size(); ++li) {
                const auto line = lines.GetAt(li);
                if (li > 0) {
                    fullText += L"\r\n";
                }
                const auto words = line.Words();
                for (uint32_t wi = 0; wi < words.Size(); ++wi) {
                    const auto w = words.GetAt(wi);
                    const std::wstring wText(w.Text());
                    if (wi > 0) {
                        fullText += L" ";
                    }
                    fullText += wText;

                    const auto r = w.BoundingRect();
                    NormalizedRect nr{
                        r.X / fw,
                        r.Y / fh,
                        (r.X + r.Width) / fw,
                        (r.Y + r.Height) / fh
                    };
                    out.words.push_back(OcrWordBox{ std::move(wText), nr.Normalized() });
                }
            }

            out.text = std::move(fullText);
            out.ok = true;
        } catch (...) {
            out.ok = false;
            out.text.clear();
            out.words.clear();
        }
    });

    ocrThread.join();
    return out;
}

} // namespace reader
