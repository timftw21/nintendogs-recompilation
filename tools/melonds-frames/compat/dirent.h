// melonDS's FATStorage.cpp includes <dirent.h> and never uses it (its directory walks go through FatFs). The MSVC runtime has no such header, so this empty one stands in.
#pragma once
