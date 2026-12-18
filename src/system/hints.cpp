#include "system/hints.h"

#include <charconv>

namespace ndogs {

int Tsv::column(std::string_view name) const {
    for (size_t i = 0; i < header.size(); ++i)
        if (header[i] == name) return static_cast<int>(i);
    return -1;
}

Tsv read_tsv(const fs::path& file) {
    Tsv t;
    const std::vector<u8> bytes = read_file(file);
    const std::string text(bytes.begin(), bytes.end());
    size_t at = 0;
    bool first = true;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        std::vector<std::string> cells;
        size_t cell = 0;
        for (;;) {
            const size_t tab = line.find('\t', cell);
            cells.push_back(line.substr(cell, tab == std::string::npos ? std::string::npos : tab - cell));
            if (tab == std::string::npos) break;
            cell = tab + 1;
        }
        if (first) t.header = std::move(cells), first = false;
        else t.rows.push_back(std::move(cells));
    }
    return t;
}

u64 parse_number(std::string_view text, bool* ok) {
    u64 v = 0;
    int base = 10;
    if (text.starts_with("0x") || text.starts_with("0X")) text.remove_prefix(2), base = 16;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), v, base);
    const bool valid = error == std::errc{} && end == text.data() + text.size() && !text.empty();
    if (ok) *ok = valid;
    else if (!valid) fail("invalid number '{}'", text);
    return v;
}

}  // namespace ndogs
