#pragma once
// What is left unreached in the code images after the exploration: every run of bytes no instruction, literal pool or
// table covers, classified as data (zeros, strings, pointer tables, other words) or as code-like but unproven, with the
// rule that failed (explore.h: judge_gap_code). Written to knowledge/code_gaps.tsv by the census.

#include <map>

#include "recompiler/explore.h"
#include "recompiler/images.h"

namespace ndogs {

struct GapSummary {
    struct Count {
        u64 runs = 0, bytes = 0;
    };
    std::map<std::string, Count> by_kind;  // kind -> runs and bytes
    u64 runs = 0, bytes = 0;
};

// The TSV text, and the totals.
std::string gap_table(const ImageSet& set, const Explored& x, GapSummary& summary);

}  // namespace ndogs
