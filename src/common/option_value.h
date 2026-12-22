#pragma once
// The value of a numeric command-line option.

#include <charconv>
#include <concepts>

#include "common/bytes.h"

namespace ndogs {

// The whole of `text` as one number from `lo` to `hi` (an integer may be hexadecimal, 0x...); a UsageError naming the option for anything else. atoi and strtoul would take "5x" for 5 and "x" for
// 0, and the command would then check something else than what was asked and report success.
template <class T>
    requires std::integral<T> || std::floating_point<T>
T option_number(std::string_view option, std::string_view text, T lo, T hi) {
    T value{};
    std::string_view digits = text;
    std::from_chars_result end{};
    if constexpr (std::integral<T>) {
        const bool hex = digits.starts_with("0x") || digits.starts_with("0X");
        if (hex) digits.remove_prefix(2);
        end = std::from_chars(digits.data(), digits.data() + digits.size(), value, hex ? 16 : 10);
    } else {
        end = std::from_chars(digits.data(), digits.data() + digits.size(), value);
    }
    if (end.ec != std::errc{} || end.ptr != digits.data() + digits.size() || !(value >= lo && value <= hi)) fail_usage("{} needs a number from {} to {}, not '{}'", option, lo, hi, text);
    return value;
}

}  // namespace ndogs
