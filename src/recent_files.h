#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace reader {

class RecentFilesStore {
public:
    static constexpr size_t kDefaultMaxEntries = 10;

    explicit RecentFilesStore(
        std::wstring registrySubKey = L"Software\\NativePdfViewer\\RecentFiles",
        size_t maxEntries = kDefaultMaxEntries);

    void Load();
    void Add(const std::wstring& filePath);
    void Clear();

    const std::vector<std::wstring>& Items() const noexcept { return m_items; }
    const std::wstring& RegistrySubKey() const noexcept { return m_registrySubKey; }

private:
    void Save() const;

    std::wstring m_registrySubKey;
    size_t m_maxEntries = kDefaultMaxEntries;
    std::vector<std::wstring> m_items;
};

} // namespace reader
