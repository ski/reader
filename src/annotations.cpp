#include "annotations.h"

#include <algorithm>

namespace reader {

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

uint64_t AnnotationStore::AddMark(
    uint32_t pageIndex,
    const NormalizedRect& rect,
    MarkStyle style,
    MarkColor color) {
    const uint64_t id = m_nextId++;
    m_marks.push_back(PageMark{
        id,
        pageIndex,
        rect.Normalized(),
        style,
        color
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
    m_marks.erase(it);
    return true;
}

std::optional<uint64_t> AnnotationStore::HitTest(uint32_t pageIndex, float normX, float normY) const noexcept {
    for (auto it = m_marks.rbegin(); it != m_marks.rend(); ++it) {
        if (it->pageIndex == pageIndex && it->rect.Contains(normX, normY)) {
            return it->id;
        }
    }
    return std::nullopt;
}

void AnnotationStore::Clear() noexcept {
    m_marks.clear();
}

} // namespace reader
