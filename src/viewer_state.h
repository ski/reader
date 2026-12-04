#pragma once

#include "renderer.h"

#include <cstdint>
#include <optional>
#include <string>

namespace reader {

struct ZoomState {
    ZoomMode mode = ZoomMode::FitWidth;
    float customZoom = 1.0f;
};

struct DocumentScrollState {
    uint32_t pageIndex = 0;
    float scrollX = 0.0f;
    float scrollY = 0.0f;
};

class ViewerStateStore {
public:
    static constexpr size_t kMaxDocumentEntries = 50;

    explicit ViewerStateStore(
        std::wstring registryRootKey = L"Software\\NativePdfViewer");

    ZoomState LoadZoomState() const;
    void SaveZoomState(const ZoomState& state) const;

    std::wstring LoadLastActiveDocument() const;
    void SaveLastActiveDocument(const std::wstring& filePath) const;

    std::optional<DocumentScrollState> LoadDocumentState(const std::wstring& filePath) const;
    void SaveDocumentState(const std::wstring& filePath, const DocumentScrollState& state) const;

    void ClearAll();

private:
    std::wstring SettingsSubKey() const;
    std::wstring DocumentStatesSubKey() const;
    static std::wstring HashFilePath(const std::wstring& filePath);
    void PruneOldDocumentStates() const;

    std::wstring m_registryRootKey;
};

} // namespace reader
