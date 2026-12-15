#pragma once
// Host CPU feature checks for the hashing fast path.

namespace ndogs {

bool cpu_has_aes();  // AES-NI (unused so far)
bool cpu_has_sha();  // SHA extensions

}  // namespace ndogs
