#include "recompiler/analysis.h"

#include <print>

namespace ndogs {

CodeAnalysis analyze_code(const InstallPaths& paths) {
    CodeAnalysis a;
    a.set = load_images(paths.local);
    const Entries entries = load_entries(paths.local);
    std::println(stderr, "exploring code in {} images", a.set.images.size());
    a.x = explore(a.set, entries);
    return a;
}

}  // namespace ndogs
