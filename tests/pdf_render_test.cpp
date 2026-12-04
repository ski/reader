#include "annotations.h"
#include "ocr_service.h"
#include "pdf_document.h"
#include "recent_files.h"
#include "renderer.h"
#include "viewer_state.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include <windows.h>
#include <winrt/base.h>

namespace {

struct TempFileGuard {
    std::filesystem::path path;
    ~TempFileGuard() {
        std::error_code ec;
        if (!path.empty()) {
            std::filesystem::remove(path, ec);
        }
    }
};

std::string BuildPdfObject(int objNum, const std::string& body) {
    return std::to_string(objNum) + " 0 obj\n" + body + "\nendobj\n";
}

bool WriteThreePagePdf(const std::filesystem::path& outPath) {
    // Object layout:
    // 1: Catalog
    // 2: Pages
    // 3: Font (Helvetica)
    // 4: Page 1 (612x792)
    // 5: Page 1 Contents
    // 6: Page 2 (792x612)
    // 7: Page 2 Contents
    // 8: Page 3 (400x400)
    // 9: Page 3 Contents

    const std::string page1Stream =
        "0.05 0.15 0.45 rg\n"
        "72 520 468 180 re f\n"
        "0.85 0.15 0.10 RG\n"
        "6 w\n"
        "72 520 468 180 re S\n"
        "0 0 0 rg\n"
        "BT /F1 28 Tf 90 450 Td (Native PDF Viewer Test Page 1) Tj ET\n";

    const std::string page2Stream =
        "0.10 0.60 0.25 rg\n"
        "100 120 592 372 re f\n"
        "0 0 0 rg\n"
        "BT /F1 24 Tf 120 80 Td (Page 2 Landscape) Tj ET\n";

    const std::string page3Stream =
        "0.15 0.15 0.15 rg\n"
        "50 50 300 300 re f\n";

    auto makeStreamObj = [](const std::string& s) {
        return "<< /Length " + std::to_string(s.size()) + " >>\nstream\n" + s + "endstream";
    };

    std::vector<std::string> objects;
    objects.push_back(BuildPdfObject(1, "<< /Type /Catalog /Pages 2 0 R >>"));
    objects.push_back(BuildPdfObject(2, "<< /Type /Pages /Kids [4 0 R 6 0 R 8 0 R] /Count 3 >>"));
    objects.push_back(BuildPdfObject(3, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"));
    objects.push_back(BuildPdfObject(4, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 3 0 R >> >> /Contents 5 0 R >>"));
    objects.push_back(BuildPdfObject(5, makeStreamObj(page1Stream)));
    objects.push_back(BuildPdfObject(6, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 792 612] /Resources << /Font << /F1 3 0 R >> >> /Contents 7 0 R >>"));
    objects.push_back(BuildPdfObject(7, makeStreamObj(page2Stream)));
    objects.push_back(BuildPdfObject(8, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 400 400] /Contents 9 0 R >>"));
    objects.push_back(BuildPdfObject(9, makeStreamObj(page3Stream)));

    std::string pdf = "%PDF-1.4\n";
    std::vector<size_t> offsets;
    offsets.reserve(objects.size() + 1);
    offsets.push_back(0);

    for (const auto& obj : objects) {
        offsets.push_back(pdf.size());
        pdf += obj;
    }

    const size_t xrefOffset = pdf.size();
    std::ostringstream xref;
    xref << "xref\n0 " << offsets.size() << "\n";
    xref << "0000000000 65535 f \n";
    for (size_t i = 1; i < offsets.size(); ++i) {
        char line[32]{};
        std::snprintf(line, sizeof(line), "%010zu 00000 n \n", offsets[i]);
        xref << line;
    }
    xref << "trailer\n<< /Size " << offsets.size() << " /Root 1 0 R >>\n";
    xref << "startxref\n" << xrefOffset << "\n%%EOF\n";
    pdf += xref.str();

    std::ofstream f(outPath, std::ios::binary | std::ios::trunc);
    if (!f) {
        return false;
    }
    f.write(pdf.data(), static_cast<std::streamsize>(pdf.size()));
    return f.good();
}

bool WriteCorruptPdf(const std::filesystem::path& outPath) {
    const std::string junk = "%PDF-1.4\nnot-a-valid-object-stream\n%%EOF\n";
    std::ofstream f(outPath, std::ios::binary | std::ios::trunc);
    if (!f) {
        return false;
    }
    f.write(junk.data(), static_cast<std::streamsize>(junk.size()));
    return f.good();
}

struct PixelStats {
    size_t whitePixels = 0;
    size_t nonWhitePixels = 0;
};

PixelStats AnalyzeBgra(const std::vector<uint8_t>& bgra) {
    PixelStats stats;
    for (size_t i = 0; i + 3 < bgra.size(); i += 4) {
        const uint8_t b = bgra[i];
        const uint8_t g = bgra[i + 1];
        const uint8_t r = bgra[i + 2];
        if (b >= 245 && g >= 245 && r >= 245) {
            ++stats.whitePixels;
        } else {
            ++stats.nonWhitePixels;
        }
    }
    return stats;
}

#define ASSERT_TRUE(cond, msg) \
    do { \
        if (!(cond)) { \
            std::cerr << "ASSERTION FAILED: " << (msg) << " (" << #cond << ")\n"; \
            return 1; \
        } \
    } while (false)

} // namespace

int main() {
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    struct UninitGuard {
        ~UninitGuard() { winrt::uninit_apartment(); }
    } uninitGuard;

    const std::filesystem::path tempDir = std::filesystem::temp_directory_path();
    const DWORD pid = GetCurrentProcessId();

    TempFileGuard validPdfGuard{ tempDir / ("native_pdf_viewer_test_" + std::to_string(pid) + ".pdf") };
    TempFileGuard corruptPdfGuard{ tempDir / ("native_pdf_viewer_corrupt_" + std::to_string(pid) + ".pdf") };
    const std::filesystem::path missingPdfPath = tempDir / ("native_pdf_viewer_missing_" + std::to_string(pid) + ".pdf");

    ASSERT_TRUE(WriteThreePagePdf(validPdfGuard.path), "Failed to generate test PDF fixture");
    ASSERT_TRUE(WriteCorruptPdf(corruptPdfGuard.path), "Failed to generate corrupt PDF fixture");

    // 1. Missing file error handling
    {
        reader::PdfDocumentWrapper doc;
        const auto res = doc.Open(missingPdfPath.wstring());
        ASSERT_TRUE(!res.ok, "Missing PDF should fail to open");
        ASSERT_TRUE(res.errorKind == reader::PdfErrorKind::FileNotFound, "Missing PDF should report FileNotFound");
        ASSERT_TRUE(!doc.IsOpen(), "Document should remain closed after failure");
    }

    // 2. Corrupt file error handling
    {
        reader::PdfDocumentWrapper doc;
        const auto res = doc.Open(corruptPdfGuard.path.wstring());
        ASSERT_TRUE(!res.ok, "Corrupt PDF should fail to open");
        ASSERT_TRUE(!doc.IsOpen(), "Document should remain closed after corrupt failure");
    }

    // 3. Valid 3-page PDF metadata verification
    reader::PdfDocumentWrapper doc;
    const auto openRes = doc.Open(validPdfGuard.path.wstring());
    ASSERT_TRUE(openRes.ok, "Valid 3-page PDF should open successfully");
    ASSERT_TRUE(doc.IsOpen(), "Document should report IsOpen() == true");
    ASSERT_TRUE(doc.PageCount() == 3, "Document should have exactly 3 pages");

    const auto p0 = doc.GetPageInfo(0);
    const auto p1 = doc.GetPageInfo(1);
    const auto p2 = doc.GetPageInfo(2);
    ASSERT_TRUE(std::abs(p0.widthDip - 816.0f) < 1.5f, "Page 1 width should be ~816 DIP");
    ASSERT_TRUE(std::abs(p0.heightDip - 1056.0f) < 1.5f, "Page 1 height should be ~1056 DIP");
    ASSERT_TRUE(std::abs(p1.widthDip - 1056.0f) < 1.5f, "Page 2 width should be ~1056 DIP");
    ASSERT_TRUE(std::abs(p1.heightDip - 816.0f) < 1.5f, "Page 2 height should be ~816 DIP");
    ASSERT_TRUE(std::abs(p2.widthDip - 533.33f) < 1.5f, "Page 3 width should be ~533.3 DIP");
    ASSERT_TRUE(std::abs(p2.heightDip - 533.33f) < 1.5f, "Page 3 height should be ~533.3 DIP");

    // 4. Headless Direct2D + IPdfRendererNative render & pixel verification
    reader::Renderer renderer;
    const HRESULT initHr = renderer.InitializeHeadless();
    ASSERT_TRUE(SUCCEEDED(initHr), "Renderer::InitializeHeadless() should succeed");

    std::vector<uint8_t> buf1;
    const HRESULT r1 = renderer.RenderPageToBgraBuffer(doc, 0, 408, 528, buf1);
    ASSERT_TRUE(SUCCEEDED(r1), "Rendering Page 1 to BGRA buffer should succeed");
    ASSERT_TRUE(buf1.size() == 408ull * 528ull * 4ull, "Page 1 buffer size should match 408x528x4");

    const PixelStats stats1 = AnalyzeBgra(buf1);
    ASSERT_TRUE(stats1.whitePixels > 1000, "Page 1 should contain white background pixels");
    ASSERT_TRUE(stats1.nonWhitePixels > 500, "Page 1 should contain rendered non-white content pixels");

    std::vector<uint8_t> buf2;
    const HRESULT r2 = renderer.RenderPageToBgraBuffer(doc, 1, 528, 408, buf2);
    ASSERT_TRUE(SUCCEEDED(r2), "Rendering Page 2 to BGRA buffer should succeed");
    ASSERT_TRUE(buf2.size() == 528ull * 408ull * 4ull, "Page 2 buffer size should match 528x408x4");

    const PixelStats stats2 = AnalyzeBgra(buf2);
    ASSERT_TRUE(stats2.nonWhitePixels > 500, "Page 2 should contain rendered non-white content pixels");
    ASSERT_TRUE(buf1 != buf2, "Page 1 and Page 2 rendered pixel buffers should differ");

    // 5. LRU cache cap verification (max 5 entries)
    std::vector<uint8_t> tmpBuf;
    ASSERT_TRUE(SUCCEEDED(renderer.RenderPageToBgraBuffer(doc, 2, 200, 200, tmpBuf)), "Render page 3 (200x200)");
    ASSERT_TRUE(SUCCEEDED(renderer.RenderPageToBgraBuffer(doc, 0, 204, 264, tmpBuf)), "Render page 1 (204x264)");
    ASSERT_TRUE(SUCCEEDED(renderer.RenderPageToBgraBuffer(doc, 1, 264, 204, tmpBuf)), "Render page 2 (264x204)");
    ASSERT_TRUE(SUCCEEDED(renderer.RenderPageToBgraBuffer(doc, 2, 300, 300, tmpBuf)), "Render page 3 (300x300)");
    ASSERT_TRUE(SUCCEEDED(renderer.RenderPageToBgraBuffer(doc, 0, 306, 396, tmpBuf)), "Render page 1 (306x396)");
    ASSERT_TRUE(renderer.CacheEntryCount() <= reader::Renderer::kMaxCacheEntries,
                "LRU cache entry count must not exceed kMaxCacheEntries (5)");
    ASSERT_TRUE(renderer.CacheMemoryBytes() <= reader::Renderer::kMaxCacheMemoryBytes,
                "LRU cache memory must not exceed kMaxCacheMemoryBytes");

    // 6. RecentFilesStore persistence, deduplication, max-entries cap, and Clear()
    {
        const std::wstring testSubKey = L"Software\\NativePdfViewerTest_" + std::to_wstring(pid) + L"\\RecentFiles";
        struct RegCleanup {
            std::wstring key;
            ~RegCleanup() {
                const auto pos = key.find_last_of(L'\\');
                const std::wstring root = (pos != std::wstring::npos) ? key.substr(0, pos) : key;
                RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str());
            }
        } regCleanup{ testSubKey };

        reader::RecentFilesStore store(testSubKey, 3);
        store.Add(L"C:\\docs\\alpha.pdf");
        store.Add(L"C:\\docs\\beta.pdf");
        store.Add(L"C:\\docs\\gamma.pdf");
        store.Add(L"c:\\docs\\ALPHA.PDF"); // case-insensitive move-to-front
        store.Add(L"C:\\docs\\delta.pdf"); // pushes out beta.pdf (cap=3)

        reader::RecentFilesStore reloaded(testSubKey, 3);
        reloaded.Load();
        ASSERT_TRUE(reloaded.Items().size() == 3, "RecentFilesStore should cap at 3 entries");
        ASSERT_TRUE(reloaded.Items()[0] == L"C:\\docs\\delta.pdf", "Most recent should be delta.pdf");
        ASSERT_TRUE(reloaded.Items()[1] == L"c:\\docs\\ALPHA.PDF", "Second most recent should be ALPHA.PDF");
        ASSERT_TRUE(reloaded.Items()[2] == L"C:\\docs\\gamma.pdf", "Third most recent should be gamma.pdf");

        reloaded.Clear();
        reader::RecentFilesStore afterClear(testSubKey, 3);
        afterClear.Load();
        ASSERT_TRUE(afterClear.Items().empty(), "RecentFilesStore should be empty after Clear()");
    }

    // 7. ViewerStateStore zoom & per-document scroll state persistence
    {
        const std::wstring testRoot = L"Software\\NativePdfViewerStateTest_" + std::to_wstring(pid);
        struct StateRegCleanup {
            std::wstring key;
            ~StateRegCleanup() {
                RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
            }
        } stateCleanup{ testRoot };

        reader::ViewerStateStore store(testRoot);
        store.SaveZoomState(reader::ZoomState{ reader::ZoomMode::Custom, 1.45f });

        const std::wstring docPath = L"C:\\Docs\\SampleBook.pdf";
        store.SaveDocumentState(docPath, reader::DocumentScrollState{ 2, 12.5f, 1480.25f });

        reader::ViewerStateStore reloaded(testRoot);
        const auto zoom = reloaded.LoadZoomState();
        ASSERT_TRUE(zoom.mode == reader::ZoomMode::Custom, "Saved zoom mode should be Custom");
        ASSERT_TRUE(std::abs(zoom.customZoom - 1.45f) < 0.005f, "Saved custom zoom should be ~1.45");

        const auto docState = reloaded.LoadDocumentState(L"c:\\docs\\samplebook.pdf");
        ASSERT_TRUE(docState.has_value(), "Saved document state should load case-insensitively");
        ASSERT_TRUE(docState->pageIndex == 2, "Saved pageIndex should be 2");
        ASSERT_TRUE(std::abs(docState->scrollX - 12.5f) < 0.01f, "Saved scrollX should be ~12.5");
        ASSERT_TRUE(std::abs(docState->scrollY - 1480.25f) < 0.01f, "Saved scrollY should be ~1480.25");

        const auto missingState = reloaded.LoadDocumentState(L"C:\\Docs\\NeverOpened.pdf");
        ASSERT_TRUE(!missingState.has_value(), "Unopened document should return nullopt");

        store.SaveLastActiveDocument(docPath);
        ASSERT_TRUE(reloaded.LoadLastActiveDocument() == docPath, "LastActiveDocument should persist");
        store.SaveLastActiveDocument(L"");
        ASSERT_TRUE(reloaded.LoadLastActiveDocument().empty(), "Clearing LastActiveDocument should remove it");
    }

    // 8. AnnotationStore & NormalizedRect / ActiveSelection
    {
        reader::AnnotationStore annotations;
        const auto id1 = annotations.AddMark(
            0,
            reader::NormalizedRect{ 0.6f, 0.4f, 0.2f, 0.1f }, // reversed coords should normalize
            reader::MarkStyle::Highlight,
            reader::MarkColor{ 255, 235, 59 });
        const auto id2 = annotations.AddMark(
            0,
            reader::NormalizedRect{ 0.3f, 0.2f, 0.5f, 0.3f },
            reader::MarkStyle::Box,
            reader::MarkColor{ 30, 136, 229 });

        ASSERT_TRUE(annotations.Marks().size() == 2, "Should have 2 marks");
        ASSERT_TRUE(annotations.Marks()[0].rect.left < annotations.Marks()[0].rect.right, "NormalizedRect left < right");
        ASSERT_TRUE(annotations.Marks()[0].rect.top < annotations.Marks()[0].rect.bottom, "NormalizedRect top < bottom");

        // Topmost overlapping mark should win HitTest
        const auto hit = annotations.HitTest(0, 0.35f, 0.25f);
        ASSERT_TRUE(hit.has_value() && *hit == id2, "HitTest should return topmost overlapping mark id2");
        ASSERT_TRUE(!annotations.HitTest(1, 0.35f, 0.25f).has_value(), "HitTest on page 1 should return nullopt");

        ASSERT_TRUE(annotations.RemoveMark(id1), "RemoveMark(id1) should succeed");
        ASSERT_TRUE(annotations.Marks().size() == 1, "Should have 1 mark after removal");

        // Undo / Redo + Edit + Disk persistence round-trip
        ASSERT_TRUE(annotations.CanUndo() && annotations.Undo(), "Undo should restore removed mark id1");
        ASSERT_TRUE(annotations.Marks().size() == 2, "Should have 2 marks after Undo");
        ASSERT_TRUE(annotations.CanRedo() && annotations.Redo(), "Redo should re-remove id1");
        ASSERT_TRUE(annotations.Marks().size() == 1, "Should have 1 mark after Redo");

        ASSERT_TRUE(annotations.UpdateMarkStyle(id2, reader::MarkStyle::Underline), "UpdateMarkStyle should succeed");
        ASSERT_TRUE(annotations.UpdateMarkColor(id2, reader::MarkColor{ 229, 57, 53 }), "UpdateMarkColor should succeed");
        ASSERT_TRUE(annotations.UpdateMarkNote(id2, L"Line 1\nLine 2\tTabbed"), "UpdateMarkNote should succeed");

        const std::filesystem::path annotDir = tempDir / ("native_pdf_annot_test_" + std::to_string(pid));
        struct AnnotDirCleanup {
            std::filesystem::path dir;
            ~AnnotDirCleanup() {
                std::error_code ec;
                std::filesystem::remove_all(dir, ec);
            }
        } annotCleanup{ annotDir };

        reader::AnnotationStore diskStore(annotDir.wstring());
        const auto savedId = diskStore.AddMark(
            1,
            reader::NormalizedRect{ 0.1f, 0.2f, 0.8f, 0.4f },
            reader::MarkStyle::Underline,
            reader::MarkColor{ 102, 187, 106 },
            L"Key insight:\nCheck linker\tstep");
        ASSERT_TRUE(diskStore.SaveForDocument(L"C:\\Books\\CSAPP.pdf"), "SaveForDocument should succeed");

        reader::AnnotationStore loadedStore(annotDir.wstring());
        ASSERT_TRUE(loadedStore.LoadForDocument(L"c:\\books\\csapp.pdf"), "LoadForDocument should succeed case-insensitively");
        ASSERT_TRUE(loadedStore.Marks().size() == 1, "Loaded store should have 1 mark");
        ASSERT_TRUE(loadedStore.Marks()[0].id == savedId, "Loaded mark id should match");
        ASSERT_TRUE(loadedStore.Marks()[0].style == reader::MarkStyle::Underline, "Loaded mark style should match");
        ASSERT_TRUE(loadedStore.Marks()[0].note == L"Key insight:\nCheck linker\tstep", "Loaded mark note should unescape newlines/tabs");

        annotations.Clear();
        ASSERT_TRUE(annotations.Marks().empty(), "Clear() should empty AnnotationStore");

        renderer.SetDocument(&doc);
        renderer.SetActiveSelection(reader::ActiveSelection{
            true,
            0,
            reader::NormalizedRect{ 0.7f, 0.8f, 0.2f, 0.3f }
        });
        const auto sel = renderer.GetActiveSelection();
        ASSERT_TRUE(sel.hasSelection && sel.rect.left < sel.rect.right, "Renderer ActiveSelection should normalize");
        renderer.ClearActiveSelection();
        ASSERT_TRUE(!renderer.GetActiveSelection().hasSelection, "ClearActiveSelection should clear");

        // 9. High-DPI region crop & PNG encoding
        reader::RegionContextPayload payload;
        const HRESULT cropHr = renderer.CaptureRegionPayload(
            doc,
            0,
            reader::NormalizedRect{ 0.1f, 0.1f, 0.9f, 0.4f },
            2.0f,
            true,
            payload);
        ASSERT_TRUE(SUCCEEDED(cropHr), "CaptureRegionPayload should succeed");
        ASSERT_TRUE(payload.widthPx > 100 && payload.heightPx > 100, "Cropped region should have high-DPI dimensions");
        ASSERT_TRUE(payload.bgraPixels.size() == static_cast<size_t>(payload.widthPx) * payload.heightPx * 4ull,
                    "Cropped BGRA buffer size should match dimensions");
        const PixelStats cropStats = AnalyzeBgra(payload.bgraPixels);
        ASSERT_TRUE(cropStats.nonWhitePixels > 500, "Cropped region on Page 1 should contain non-white rendered content");
        ASSERT_TRUE(payload.pngBytes.size() > 16, "Encoded PNG bytes should be non-empty");
        ASSERT_TRUE(payload.pngBytes[0] == 0x89 && payload.pngBytes[1] == 'P' &&
                    payload.pngBytes[2] == 'N' && payload.pngBytes[3] == 'G',
                    "Encoded PNG should start with PNG signature");

        // 10. Windows.Media.Ocr word & text extraction on Page 1
        std::vector<uint8_t> ocrPageBgra;
        ASSERT_TRUE(SUCCEEDED(renderer.RenderPageToBgraBuffer(doc, 0, 1224, 1584, ocrPageBgra)),
                    "Render Page 1 at 1224x1584 for OCR should succeed");
        reader::OcrService ocrService;
        const reader::OcrResultData ocrData = ocrService.RecognizeBgraBuffer(1224, 1584, ocrPageBgra);
        ASSERT_TRUE(ocrData.ok, "Windows.Media.Ocr should succeed on rendered Page 1");
        ASSERT_TRUE(!ocrData.words.empty(), "OCR should detect words on Page 1");
        ASSERT_TRUE(ocrData.text.find(L"Test") != std::wstring::npos ||
                    ocrData.text.find(L"Page") != std::wstring::npos ||
                    ocrData.text.find(L"PDF") != std::wstring::npos,
                    "OCR text should recognize words from Page 1");

        // 11. Medium-style floating toolbar layout & hit-testing
        renderer.Resize(1024, 768);
        renderer.SetDocument(&doc);
        renderer.SetSelectionDragging(false);
        renderer.SetActiveSelection(reader::ActiveSelection{
            true,
            0,
            reader::NormalizedRect{ 0.2f, 0.25f, 0.6f, 0.35f }
        });
        renderer.RebuildFloatingToolbarLayout();
        ASSERT_TRUE(renderer.IsFloatingToolbarVisible(), "Floating toolbar should be visible for ActiveSelection");
        const D2D1_RECT_F pill = renderer.FloatingToolbarRect();
        ASSERT_TRUE(pill.right > pill.left && pill.bottom > pill.top, "Toolbar rect should have positive dimensions");
        const float midY = (pill.top + pill.bottom) * 0.5f;
        ASSERT_TRUE(renderer.HitTestFloatingToolbar(pill.left + 14.0f, midY) == reader::FloatingAction::HighlightYellow,
                    "First button in floating toolbar should hit HighlightYellow");
        ASSERT_TRUE(renderer.HitTestFloatingToolbar(0.0f, 0.0f) == reader::FloatingAction::None,
                    "Point outside toolbar should hit FloatingAction::None");
        renderer.ClearActiveSelection();
        renderer.RebuildFloatingToolbarLayout();
        ASSERT_TRUE(!renderer.IsFloatingToolbarVisible(), "Floating toolbar should hide after ClearActiveSelection");

        // 12. Margin sticky-note card (wide gutter) vs Pin badge (narrow viewport)
        reader::AnnotationStore noteStore;
        const auto noteId = noteStore.AddMark(
            0,
            reader::NormalizedRect{ 0.1f, 0.2f, 0.5f, 0.3f },
            reader::MarkStyle::Highlight,
            reader::MarkColor{ 255, 235, 59 },
            L"Sticky note test");
        renderer.SetAnnotations(&noteStore);

        // Wide viewport with FitPage -> plenty of right gutter for margin card
        renderer.SetZoomMode(reader::ZoomMode::FitPage);
        renderer.Resize(1400, 800);
        renderer.RebuildNoteTargets();
        ASSERT_TRUE(renderer.NoteTargets().size() == 1, "Should have 1 note target in wide viewport");
        ASSERT_TRUE(renderer.NoteTargets()[0].isMarginCard, "Wide viewport should render margin sticky-note card");
        const D2D1_RECT_F cardRc = renderer.NoteTargets()[0].rect;
        const auto hitCard = renderer.HitTestNoteTarget((cardRc.left + cardRc.right) * 0.5f, (cardRc.top + cardRc.bottom) * 0.5f);
        ASSERT_TRUE(hitCard.has_value() && *hitCard == noteId, "HitTestNoteTarget should hit margin card");

        // Narrow viewport with FitWidth -> collapses to pin badge
        renderer.SetZoomMode(reader::ZoomMode::FitWidth);
        renderer.Resize(500, 800);
        renderer.RebuildNoteTargets();
        ASSERT_TRUE(renderer.NoteTargets().size() == 1, "Should have 1 note target in narrow viewport");
        ASSERT_TRUE(!renderer.NoteTargets()[0].isMarginCard, "Narrow viewport should fall back to pin badge");
        const D2D1_RECT_F pinRc = renderer.NoteTargets()[0].rect;
        const auto hitPin = renderer.HitTestNoteTarget((pinRc.left + pinRc.right) * 0.5f, (pinRc.top + pinRc.bottom) * 0.5f);
        ASSERT_TRUE(hitPin.has_value() && *hitPin == noteId, "HitTestNoteTarget should hit pin badge");
        renderer.SetAnnotations(nullptr);
    }

    std::cout << "All pdf_render_test assertions passed. CacheEntries=" << renderer.CacheEntryCount() << "\n";
    return 0;
}
