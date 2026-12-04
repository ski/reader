#include "viewer_state.h"

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <vector>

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

bool ReadDword(HKEY key, const wchar_t* name, DWORD& outValue) noexcept {
    DWORD type = 0;
    DWORD size = sizeof(outValue);
    return RegQueryValueExW(
               key,
               name,
               nullptr,
               &type,
               reinterpret_cast<LPBYTE>(&outValue),
               &size) == ERROR_SUCCESS &&
           type == REG_DWORD &&
           size == sizeof(outValue);
}

bool ReadQword(HKEY key, const wchar_t* name, uint64_t& outValue) noexcept {
    DWORD type = 0;
    DWORD size = sizeof(outValue);
    return RegQueryValueExW(
               key,
               name,
               nullptr,
               &type,
               reinterpret_cast<LPBYTE>(&outValue),
               &size) == ERROR_SUCCESS &&
           type == REG_QWORD &&
           size == sizeof(outValue);
}

std::wstring ReadString(HKEY key, const wchar_t* name) {
    DWORD type = 0;
    DWORD byteSize = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &byteSize) != ERROR_SUCCESS ||
        type != REG_SZ ||
        byteSize < sizeof(wchar_t)) {
        return {};
    }

    std::wstring buffer(byteSize / sizeof(wchar_t), L'\0');
    if (RegQueryValueExW(
            key,
            name,
            nullptr,
            &type,
            reinterpret_cast<LPBYTE>(buffer.data()),
            &byteSize) != ERROR_SUCCESS) {
        return {};
    }

    while (!buffer.empty() && buffer.back() == L'\0') {
        buffer.pop_back();
    }
    return buffer;
}

void WriteDword(HKEY key, const wchar_t* name, DWORD value) noexcept {
    RegSetValueExW(
        key,
        name,
        0,
        REG_DWORD,
        reinterpret_cast<const BYTE*>(&value),
        sizeof(value));
}

void WriteQword(HKEY key, const wchar_t* name, uint64_t value) noexcept {
    RegSetValueExW(
        key,
        name,
        0,
        REG_QWORD,
        reinterpret_cast<const BYTE*>(&value),
        sizeof(value));
}

void WriteString(HKEY key, const wchar_t* name, const std::wstring& value) noexcept {
    const DWORD byteSize = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    RegSetValueExW(
        key,
        name,
        0,
        REG_SZ,
        reinterpret_cast<const BYTE*>(value.c_str()),
        byteSize);
}

} // namespace

ViewerStateStore::ViewerStateStore(std::wstring registryRootKey)
    : m_registryRootKey(std::move(registryRootKey)) {}

std::wstring ViewerStateStore::SettingsSubKey() const {
    return m_registryRootKey + L"\\Settings";
}

std::wstring ViewerStateStore::DocumentStatesSubKey() const {
    return m_registryRootKey + L"\\DocumentState";
}

std::wstring ViewerStateStore::HashFilePath(const std::wstring& filePath) {
    uint64_t hash = 14695981039346656037ull;
    for (wchar_t ch : filePath) {
        const wchar_t lower = static_cast<wchar_t>(towlower(ch));
        hash ^= static_cast<uint64_t>(lower);
        hash *= 1099511628211ull;
    }
    wchar_t hex[17]{};
    swprintf_s(hex, L"%016llX", static_cast<unsigned long long>(hash));
    return hex;
}

ZoomState ViewerStateStore::LoadZoomState() const {
    ZoomState state{};
    if (m_registryRootKey.empty()) {
        return state;
    }

    ScopedRegKey reg;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            SettingsSubKey().c_str(),
            0,
            KEY_READ,
            &reg.key) != ERROR_SUCCESS ||
        !reg.key) {
        return state;
    }

    DWORD modeVal = 0;
    if (ReadDword(reg.key, L"ZoomMode", modeVal) && modeVal <= 2) {
        state.mode = static_cast<ZoomMode>(modeVal);
    }

    DWORD zoomMilli = 0;
    if (ReadDword(reg.key, L"CustomZoomMilli", zoomMilli)) {
        state.customZoom = std::clamp(
            static_cast<float>(zoomMilli) / 1000.0f,
            Renderer::kMinZoom,
            Renderer::kMaxZoom);
    }

    return state;
}

void ViewerStateStore::SaveZoomState(const ZoomState& state) const {
    if (m_registryRootKey.empty()) {
        return;
    }

    ScopedRegKey reg;
    if (RegCreateKeyExW(
            HKEY_CURRENT_USER,
            SettingsSubKey().c_str(),
            0,
            nullptr,
            REG_OPTION_NON_VOLATILE,
            KEY_WRITE,
            nullptr,
            &reg.key,
            nullptr) != ERROR_SUCCESS ||
        !reg.key) {
        return;
    }

    const DWORD modeVal = static_cast<DWORD>(state.mode);
    const float clampedZoom = std::clamp(state.customZoom, Renderer::kMinZoom, Renderer::kMaxZoom);
    const DWORD zoomMilli = static_cast<DWORD>(std::lround(clampedZoom * 1000.0f));

    WriteDword(reg.key, L"ZoomMode", modeVal);
    WriteDword(reg.key, L"CustomZoomMilli", zoomMilli);
}

std::wstring ViewerStateStore::LoadLastActiveDocument() const {
    if (m_registryRootKey.empty()) {
        return {};
    }

    ScopedRegKey reg;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            SettingsSubKey().c_str(),
            0,
            KEY_READ,
            &reg.key) != ERROR_SUCCESS ||
        !reg.key) {
        return {};
    }

    return ReadString(reg.key, L"LastActiveDocument");
}

void ViewerStateStore::SaveLastActiveDocument(const std::wstring& filePath) const {
    if (m_registryRootKey.empty()) {
        return;
    }

    ScopedRegKey reg;
    if (RegCreateKeyExW(
            HKEY_CURRENT_USER,
            SettingsSubKey().c_str(),
            0,
            nullptr,
            REG_OPTION_NON_VOLATILE,
            KEY_WRITE,
            nullptr,
            &reg.key,
            nullptr) != ERROR_SUCCESS ||
        !reg.key) {
        return;
    }

    if (filePath.empty()) {
        RegDeleteValueW(reg.key, L"LastActiveDocument");
    } else {
        WriteString(reg.key, L"LastActiveDocument", filePath);
    }
}

std::optional<DocumentScrollState> ViewerStateStore::LoadDocumentState(const std::wstring& filePath) const {
    if (m_registryRootKey.empty() || filePath.empty()) {
        return std::nullopt;
    }

    const std::wstring entryKey = DocumentStatesSubKey() + L"\\" + HashFilePath(filePath);
    ScopedRegKey reg;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            entryKey.c_str(),
            0,
            KEY_READ,
            &reg.key) != ERROR_SUCCESS ||
        !reg.key) {
        return std::nullopt;
    }

    const std::wstring storedPath = ReadString(reg.key, L"Path");
    if (storedPath.empty() || _wcsicmp(storedPath.c_str(), filePath.c_str()) != 0) {
        return std::nullopt;
    }

    DocumentScrollState state{};
    DWORD pageIdx = 0;
    DWORD scrollXMilli = 0;
    DWORD scrollYMilli = 0;
    if (ReadDword(reg.key, L"PageIndex", pageIdx)) {
        state.pageIndex = pageIdx;
    }
    if (ReadDword(reg.key, L"ScrollXMilli", scrollXMilli)) {
        state.scrollX = static_cast<float>(scrollXMilli) / 1000.0f;
    }
    if (ReadDword(reg.key, L"ScrollYMilli", scrollYMilli)) {
        state.scrollY = static_cast<float>(scrollYMilli) / 1000.0f;
    }

    return state;
}

void ViewerStateStore::SaveDocumentState(const std::wstring& filePath, const DocumentScrollState& state) const {
    if (m_registryRootKey.empty() || filePath.empty()) {
        return;
    }

    const std::wstring entryKey = DocumentStatesSubKey() + L"\\" + HashFilePath(filePath);
    ScopedRegKey reg;
    if (RegCreateKeyExW(
            HKEY_CURRENT_USER,
            entryKey.c_str(),
            0,
            nullptr,
            REG_OPTION_NON_VOLATILE,
            KEY_WRITE,
            nullptr,
            &reg.key,
            nullptr) != ERROR_SUCCESS ||
        !reg.key) {
        return;
    }

    const DWORD scrollXMilli = static_cast<DWORD>(std::max<long>(0, std::lround(state.scrollX * 1000.0f)));
    const DWORD scrollYMilli = static_cast<DWORD>(std::max<long>(0, std::lround(state.scrollY * 1000.0f)));

    WriteString(reg.key, L"Path", filePath);
    WriteDword(reg.key, L"PageIndex", state.pageIndex);
    WriteDword(reg.key, L"ScrollXMilli", scrollXMilli);
    WriteDword(reg.key, L"ScrollYMilli", scrollYMilli);
    WriteQword(reg.key, L"UpdatedTick", GetTickCount64());

    PruneOldDocumentStates();
}

void ViewerStateStore::PruneOldDocumentStates() const {
    ScopedRegKey root;
    const std::wstring docRoot = DocumentStatesSubKey();
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            docRoot.c_str(),
            0,
            KEY_READ | KEY_WRITE,
            &root.key) != ERROR_SUCCESS ||
        !root.key) {
        return;
    }

    struct EntryMeta {
        std::wstring name;
        uint64_t tick = 0;
    };
    std::vector<EntryMeta> entries;

    wchar_t subName[128]{};
    for (DWORD i = 0;; ++i) {
        DWORD nameLen = static_cast<DWORD>(std::size(subName));
        const LSTATUS st = RegEnumKeyExW(
            root.key,
            i,
            subName,
            &nameLen,
            nullptr,
            nullptr,
            nullptr,
            nullptr);
        if (st == ERROR_NO_MORE_ITEMS) {
            break;
        }
        if (st != ERROR_SUCCESS) {
            continue;
        }

        ScopedRegKey child;
        uint64_t tick = 0;
        if (RegOpenKeyExW(root.key, subName, 0, KEY_READ, &child.key) == ERROR_SUCCESS && child.key) {
            (void)ReadQword(child.key, L"UpdatedTick", tick);
        }
        entries.push_back(EntryMeta{ std::wstring(subName, nameLen), tick });
    }

    if (entries.size() <= kMaxDocumentEntries) {
        return;
    }

    std::sort(entries.begin(), entries.end(), [](const EntryMeta& a, const EntryMeta& b) {
        return a.tick > b.tick;
    });

    for (size_t i = kMaxDocumentEntries; i < entries.size(); ++i) {
        RegDeleteTreeW(root.key, entries[i].name.c_str());
    }
}

void ViewerStateStore::ClearAll() {
    if (!m_registryRootKey.empty()) {
        RegDeleteTreeW(HKEY_CURRENT_USER, m_registryRootKey.c_str());
    }
}

} // namespace reader
