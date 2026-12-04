#include "annotations.h"

#include <algorithm>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <sstream>

#include <windows.h>

namespace reader {

namespace {

std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8,
        0,
        wide.data(),
        static_cast<int>(wide.size()),
        nullptr,
        0,
        nullptr,
        nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string utf8(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8,
        0,
        wide.data(),
        static_cast<int>(wide.size()),
        utf8.data(),
        needed,
        nullptr,
        nullptr);
    return utf8;
}

std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8,
        0,
        utf8.data(),
        static_cast<int>(utf8.size()),
        nullptr,
        0);
    if (needed <= 0) {
        return {};
    }
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8,
        0,
        utf8.data(),
        static_cast<int>(utf8.size()),
        wide.data(),
        needed);
    return wide;
}

std::string EscapeField(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char ch : s) {
        if (ch == '\\') {
            out += "\\\\";
        } else if (ch == '\t') {
            out += "\\t";
        } else if (ch == '\n') {
            out += "\\n";
        } else if (ch == '\r') {
            out += "\\r";
        } else {
            out += ch;
        }
    }
    return out;
}

std::string UnescapeField(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            const char next = s[i + 1];
            if (next == '\\') {
                out += '\\';
                ++i;
            } else if (next == 't') {
                out += '\t';
                ++i;
            } else if (next == 'n') {
                out += '\n';
                ++i;
            } else if (next == 'r') {
                out += '\r';
                ++i;
            } else {
                out += s[i];
            }
        } else {
            out += s[i];
        }
    }
    return out;
}

std::vector<std::string> SplitTabs(const std::string& line) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (true) {
        const size_t pos = line.find('\t', start);
        if (pos == std::string::npos) {
            parts.push_back(line.substr(start));
            break;
        }
        parts.push_back(line.substr(start, pos - start));
        start = pos + 1;
    }
    return parts;
}

std::wstring HashPathHex(const std::wstring& filePath) {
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

} // namespace

NormalizedRect NormalizedRect::Normalized() const noexcept {
    const float l = std::clamp(std::min(left, right), 0.0f, 1.0f);
    const float r = std::clamp(std::max(left, right), 0.0f, 1.0f);
    const float t = std::clamp(std::min(top, bottom), 0.0f, 1.0f);
    const float b = std::clamp(std::max(top, bottom), 0.0f, 1.0f);
    return NormalizedRect{ l, t, r, b };
}

float NormalizedRect::Width() const noexcept {
    return std::max(0.0f, right - left);
}

float NormalizedRect::Height() const noexcept {
    return std::max(0.0f, bottom - top);
}

bool NormalizedRect::Contains(float x, float y) const noexcept {
    return x >= left && x <= right && y >= top && y <= bottom;
}

AnnotationStore::AnnotationStore(std::wstring storageDir)
    : m_storageDir(storageDir.empty() ? DefaultStorageDirectory() : std::move(storageDir)) {}

std::wstring AnnotationStore::DefaultStorageDirectory() {
    wchar_t buf[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, static_cast<DWORD>(std::size(buf)));
    if (len > 0 && len < std::size(buf)) {
        return (std::filesystem::path(buf) / L"NativePdfViewer" / L"annotations").wstring();
    }
    return (std::filesystem::temp_directory_path() / L"NativePdfViewer" / L"annotations").wstring();
}

std::wstring AnnotationStore::DocumentFilePath(const std::wstring& filePath) const {
    if (m_storageDir.empty() || filePath.empty()) {
        return {};
    }
    return (std::filesystem::path(m_storageDir) / (HashPathHex(filePath) + L".tsv")).wstring();
}

void AnnotationStore::PushUndoSnapshot() {
    static constexpr size_t kMaxUndoDepth = 50;
    m_undoStack.push_back(m_marks);
    if (m_undoStack.size() > kMaxUndoDepth) {
        m_undoStack.erase(m_undoStack.begin());
    }
    m_redoStack.clear();
}

uint64_t AnnotationStore::AddMark(
    uint32_t pageIndex,
    const NormalizedRect& rect,
    MarkStyle style,
    MarkColor color,
    std::wstring note) {
    PushUndoSnapshot();
    const uint64_t id = m_nextId++;
    m_marks.push_back(PageMark{
        id,
        pageIndex,
        rect.Normalized(),
        style,
        color,
        std::move(note),
        {}
    });
    return id;
}

bool AnnotationStore::RemoveMark(uint64_t id) {
    const auto it = std::find_if(
        m_marks.begin(),
        m_marks.end(),
        [id](const PageMark& m) { return m.id == id; });
    if (it == m_marks.end()) {
        return false;
    }
    PushUndoSnapshot();
    m_marks.erase(it);
    return true;
}

bool AnnotationStore::UpdateMarkStyle(uint64_t id, MarkStyle style) {
    for (auto& m : m_marks) {
        if (m.id == id) {
            if (m.style == style) {
                return true;
            }
            PushUndoSnapshot();
            m.style = style;
            return true;
        }
    }
    return false;
}

bool AnnotationStore::UpdateMarkColor(uint64_t id, MarkColor color) {
    for (auto& m : m_marks) {
        if (m.id == id) {
            if (m.color.r == color.r && m.color.g == color.g && m.color.b == color.b) {
                return true;
            }
            PushUndoSnapshot();
            m.color = color;
            return true;
        }
    }
    return false;
}

bool AnnotationStore::UpdateMarkNote(uint64_t id, const std::wstring& note) {
    for (auto& m : m_marks) {
        if (m.id == id) {
            if (m.note == note) {
                return true;
            }
            PushUndoSnapshot();
            m.note = note;
            return true;
        }
    }
    return false;
}

const PageMark* AnnotationStore::FindMark(uint64_t id) const noexcept {
    for (const auto& m : m_marks) {
        if (m.id == id) {
            return &m;
        }
    }
    return nullptr;
}

std::optional<uint64_t> AnnotationStore::HitTest(uint32_t pageIndex, float normX, float normY) const noexcept {
    for (auto it = m_marks.rbegin(); it != m_marks.rend(); ++it) {
        if (it->pageIndex == pageIndex && it->rect.Contains(normX, normY)) {
            return it->id;
        }
    }
    return std::nullopt;
}

void AnnotationStore::Clear() {
    if (!m_marks.empty()) {
        PushUndoSnapshot();
        m_marks.clear();
    }
}

bool AnnotationStore::Undo() {
    if (m_undoStack.empty()) {
        return false;
    }
    m_redoStack.push_back(std::move(m_marks));
    m_marks = std::move(m_undoStack.back());
    m_undoStack.pop_back();
    return true;
}

bool AnnotationStore::Redo() {
    if (m_redoStack.empty()) {
        return false;
    }
    m_undoStack.push_back(std::move(m_marks));
    m_marks = std::move(m_redoStack.back());
    m_redoStack.pop_back();
    return true;
}

bool AnnotationStore::LoadForDocument(const std::wstring& filePath) {
    m_marks.clear();
    m_undoStack.clear();
    m_redoStack.clear();
    m_nextId = 1;

    const std::wstring storePath = DocumentFilePath(filePath);
    if (storePath.empty()) {
        return false;
    }

    std::ifstream in(std::filesystem::path(storePath), std::ios::binary);
    if (!in) {
        return false;
    }

    std::string header;
    if (!std::getline(in, header)) {
        return false;
    }
    if (!header.empty() && header.back() == '\r') {
        header.pop_back();
    }
    if (header != "NPV_ANNOT_V1") {
        return false;
    }

    std::string docLine;
    if (!std::getline(in, docLine)) {
        return false;
    }

    std::string line;
    uint64_t maxId = 0;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        const auto cols = SplitTabs(line);
        if (cols.size() < 12) {
            continue;
        }
        try {
            PageMark m{};
            m.id = std::stoull(cols[0]);
            m.pageIndex = static_cast<uint32_t>(std::stoul(cols[1]));
            m.rect.left = std::stof(cols[2]);
            m.rect.top = std::stof(cols[3]);
            m.rect.right = std::stof(cols[4]);
            m.rect.bottom = std::stof(cols[5]);
            m.rect = m.rect.Normalized();
            const unsigned long styleVal = std::stoul(cols[6]);
            m.style = (styleVal <= 2) ? static_cast<MarkStyle>(styleVal) : MarkStyle::Highlight;
            m.color.r = static_cast<uint8_t>(std::clamp(std::stoi(cols[7]), 0, 255));
            m.color.g = static_cast<uint8_t>(std::clamp(std::stoi(cols[8]), 0, 255));
            m.color.b = static_cast<uint8_t>(std::clamp(std::stoi(cols[9]), 0, 255));
            m.note = Utf8ToWide(UnescapeField(cols[10]));
            m.threadId = Utf8ToWide(UnescapeField(cols[11]));
            maxId = std::max(maxId, m.id);
            m_marks.push_back(std::move(m));
        } catch (...) {
            continue;
        }
    }

    m_nextId = maxId + 1;
    return true;
}

bool AnnotationStore::SaveForDocument(const std::wstring& filePath) const {
    const std::wstring storePath = DocumentFilePath(filePath);
    if (storePath.empty()) {
        return false;
    }

    std::error_code ec;
    if (m_marks.empty()) {
        std::filesystem::remove(std::filesystem::path(storePath), ec);
        return true;
    }

    std::filesystem::create_directories(std::filesystem::path(storePath).parent_path(), ec);
    std::ofstream out(std::filesystem::path(storePath), std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }

    out << "NPV_ANNOT_V1\n";
    out << EscapeField(WideToUtf8(filePath)) << "\n";
    for (const auto& m : m_marks) {
        out << m.id << '\t'
            << m.pageIndex << '\t'
            << m.rect.left << '\t'
            << m.rect.top << '\t'
            << m.rect.right << '\t'
            << m.rect.bottom << '\t'
            << static_cast<unsigned int>(m.style) << '\t'
            << static_cast<unsigned int>(m.color.r) << '\t'
            << static_cast<unsigned int>(m.color.g) << '\t'
            << static_cast<unsigned int>(m.color.b) << '\t'
            << EscapeField(WideToUtf8(m.note)) << '\t'
            << EscapeField(WideToUtf8(m.threadId)) << '\n';
    }
    return out.good();
}

} // namespace reader
