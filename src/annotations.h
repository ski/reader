#pragma once

#include <cstdint>
#include <optional>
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
};

class AnnotationStore {
public:
    uint64_t AddMark(
        uint32_t pageIndex,
        const NormalizedRect& rect,
        MarkStyle style,
        MarkColor color);

    bool RemoveMark(uint64_t id);
    std::optional<uint64_t> HitTest(uint32_t pageIndex, float normX, float normY) const noexcept;
    const std::vector<PageMark>& Marks() const noexcept { return m_marks; }
    void Clear() noexcept;

private:
    std::vector<PageMark> m_marks;
    uint64_t m_nextId = 1;
};

} // namespace reader
