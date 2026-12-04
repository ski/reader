#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace reader {

enum class MarkStyle {
    Highlight,
    Underline,
    Box
};

struct NormalizedRect {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;

    NormalizedRect Normalized() const noexcept;
    float Width() const noexcept;
    float Height() const noexcept;
    bool Contains(float x, float y) const noexcept;
};

struct MarkColor {
    uint8_t r = 255;
    uint8_t g = 235;
    uint8_t b = 59;
};

struct PageMark {
    uint64_t id = 0;
    uint32_t pageIndex = 0;
    NormalizedRect rect;
    MarkStyle style = MarkStyle::Highlight;
    MarkColor color;
    std::wstring note;
    std::wstring threadId;
};

class AnnotationStore {
public:
    explicit AnnotationStore(std::wstring storageDir = {});

    uint64_t AddMark(
        uint32_t pageIndex,
        const NormalizedRect& rect,
        MarkStyle style,
        MarkColor color,
        std::wstring note = {});

    bool RemoveMark(uint64_t id);
    bool UpdateMarkStyle(uint64_t id, MarkStyle style);
    bool UpdateMarkColor(uint64_t id, MarkColor color);
    bool UpdateMarkNote(uint64_t id, const std::wstring& note);

    const PageMark* FindMark(uint64_t id) const noexcept;
    std::optional<uint64_t> HitTest(uint32_t pageIndex, float normX, float normY) const noexcept;
    const std::vector<PageMark>& Marks() const noexcept { return m_marks; }
    void Clear();

    bool CanUndo() const noexcept { return !m_undoStack.empty(); }
    bool CanRedo() const noexcept { return !m_redoStack.empty(); }
    bool Undo();
    bool Redo();

    bool LoadForDocument(const std::wstring& filePath);
    bool SaveForDocument(const std::wstring& filePath) const;

    static std::wstring DefaultStorageDirectory();

private:
    void PushUndoSnapshot();
    std::wstring DocumentFilePath(const std::wstring& filePath) const;

    std::wstring m_storageDir;
    std::vector<PageMark> m_marks;
    std::vector<std::vector<PageMark>> m_undoStack;
    std::vector<std::vector<PageMark>> m_redoStack;
    uint64_t m_nextId = 1;
};

} // namespace reader
