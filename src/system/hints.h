#pragma once
// Reader for the hand-written tab-separated files in knowledge/hints (a header row, then rows; a cell may be empty).

#include "common/file.h"

namespace ndogs {

struct Tsv {
    std::vector<std::string> header;
    std::vector<std::vector<std::string>> rows;
    // The index of a column, or -1.
    int column(std::string_view name) const;
};

Tsv read_tsv(const fs::path& file);

// A number written as decimal or 0x hexadecimal.
u64 parse_number(std::string_view text, bool* ok = nullptr);

}  // namespace ndogs
