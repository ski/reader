#include "recent_files.h"

#include <algorithm>
#include <cwchar>

#include <windows.h>

namespace reader {

namespace {

struct ScopedRegKey {
    HKEY key = nullptr;
    ~ScopedRegKey() {
        if (key) {
            RegCloseKey(key);
        }
    }
    ScopedRegKey() = default;
    ScopedRegKey(const ScopedRegKey&) = delete;
    ScopedRegKey& operator=(const ScopedRegKey&) = delete;
};

bool EqualsIgnoreCase(const std::wstring& a, const std::wstring& b) noexcept {
    return _wcsicmp(a.c_str(), b.c_str()) == 0;
}

std::wstring MakeValueName(size_t index) {
    return L"Item" + std::to_wstring(index);
}

} // namespace

RecentFilesStore::RecentFilesStore(std::wstring registrySubKey, size_t maxEntries)
    : m_registrySubKey(std::move(registrySubKey)),
      m_maxEntries(std::max<size_t>(1, maxEntries)) {}

void RecentFilesStore::Load() {
    m_items.clear();
    if (m_registrySubKey.empty()) {
        return;
    }

    ScopedRegKey reg;
    const LSTATUS openStatus = RegOpenKeyExW(
        HKEY_CURRENT_USER,
        m_registrySubKey.c_str(),
        0,
        KEY_READ,
        &reg.key);
    if (openStatus != ERROR_SUCCESS || !reg.key) {
        return;
    }

    for (size_t i = 0; i < m_maxEntries; ++i) {
        const std::wstring valueName = MakeValueName(i);
        DWORD type = 0;
        DWORD byteSize = 0;
        const LSTATUS querySizeStatus = RegQueryValueExW(
            reg.key,
            valueName.c_str(),
            nullptr,
            &type,
            nullptr,
            &byteSize);
        if (querySizeStatus != ERROR_SUCCESS || type != REG_SZ || byteSize < sizeof(wchar_t)) {
            continue;
        }

        std::wstring buffer(byteSize / sizeof(wchar_t), L'\0');
        const LSTATUS queryDataStatus = RegQueryValueExW(
            reg.key,
            valueName.c_str(),
            nullptr,
            &type,
            reinterpret_cast<LPBYTE>(buffer.data()),
            &byteSize);
        if (queryDataStatus != ERROR_SUCCESS) {
            continue;
        }

        while (!buffer.empty() && buffer.back() == L'\0') {
            buffer.pop_back();
        }
        if (buffer.empty()) {
            continue;
        }

        const bool duplicate = std::any_of(
            m_items.begin(),
            m_items.end(),
            [&](const std::wstring& existing) { return EqualsIgnoreCase(existing, buffer); });
        if (!duplicate) {
            m_items.push_back(std::move(buffer));
        }
    }
}

void RecentFilesStore::Add(const std::wstring& filePath) {
    if (filePath.empty()) {
        return;
    }

    m_items.erase(
        std::remove_if(
            m_items.begin(),
            m_items.end(),
            [&](const std::wstring& existing) { return EqualsIgnoreCase(existing, filePath); }),
        m_items.end());

    m_items.insert(m_items.begin(), filePath);
    if (m_items.size() > m_maxEntries) {
        m_items.resize(m_maxEntries);
    }

    Save();
}

void RecentFilesStore::Clear() {
    m_items.clear();
    if (!m_registrySubKey.empty()) {
        RegDeleteTreeW(HKEY_CURRENT_USER, m_registrySubKey.c_str());
    }
}

void RecentFilesStore::Save() const {
    if (m_registrySubKey.empty()) {
        return;
    }

    ScopedRegKey reg;
    const LSTATUS createStatus = RegCreateKeyExW(
        HKEY_CURRENT_USER,
        m_registrySubKey.c_str(),
        0,
        nullptr,
        REG_OPTION_NON_VOLATILE,
        KEY_WRITE | KEY_READ,
        nullptr,
        &reg.key,
        nullptr);
    if (createStatus != ERROR_SUCCESS || !reg.key) {
        return;
    }

    for (size_t i = 0; i < m_maxEntries; ++i) {
        const std::wstring valueName = MakeValueName(i);
        if (i < m_items.size()) {
            const auto& val = m_items[i];
            const DWORD byteSize = static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t));
            RegSetValueExW(
                reg.key,
                valueName.c_str(),
                0,
                REG_SZ,
                reinterpret_cast<const BYTE*>(val.c_str()),
                byteSize);
        } else {
            RegDeleteValueW(reg.key, valueName.c_str());
        }
    }
}

} // namespace reader
