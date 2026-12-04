#pragma once

#include "annotations.h"

#include <cstdint>
#include <string>
#include <vector>

namespace reader {

struct OcrWordBox {
    std::wstring text;
    NormalizedRect rect;
};

struct OcrResultData {
    bool ok = false;
    std::wstring text;
    std::vector<OcrWordBox> words;
};

class OcrService {
public:
    OcrService() = default;
    ~OcrService() = default;

    OcrResultData RecognizeBgraBuffer(
        uint32_t widthPx,
        uint32_t heightPx,
        const std::vector<uint8_t>& bgra) const;
};

} // namespace reader
