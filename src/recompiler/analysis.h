#pragma once
// The code analysis census and recompile share: the extracted images and the reachability result
// over them (DESIGN.txt section 8: "reuse indexed analysis instead of rescanning").

#include "install/install.h"
#include "recompiler/explore.h"

namespace ndogs {

struct CodeAnalysis {
    ImageSet set;
    Explored x;
};

// Loads the images and entries under data/local and explores them. Prints one progress line to stderr.
CodeAnalysis analyze_code(const InstallPaths& paths);

}  // namespace ndogs
