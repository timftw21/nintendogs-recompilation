#pragma once
// Which host sound device is used, for the output and the microphone, and when a device that came or went means opening it again. No SDL here, so that `selftest` decides about devices that do not exist.
//
// SDL moves a stream that was opened on the default device by itself when the default changes. It does not move one opened on a device the player chose: after that device is gone the stream goes on
// into nothing (or records silence) and says so only with a "removed" event. A stream that found no device at the start is never opened by SDL either.

#include <string_view>

namespace ndogs {

// How well a device answers to the name in the settings (a part of a device's name): 0 not at all, 1 its name holds it, 2 it is that name. No name asks for the default device: nothing is better.
inline int audio_device_match(std::string_view name, std::string_view wanted) {
    if (wanted.empty() || !name.contains(wanted)) return 0;
    return name == wanted ? 2 : 1;
}

struct AudioDeviceChange {
    bool added = false;       // a device appeared, else one went away
    bool in_use = false;      // removed: it is the one this stream was opened on
    std::string_view name;    // added: its name
};

// True when the stream should be opened again (or, when none is open, tried now).
inline bool audio_device_reopen(bool is_open, std::string_view wanted, std::string_view current, const AudioDeviceChange& change) {
    if (!change.added) return is_open && change.in_use;
    return !is_open || audio_device_match(change.name, wanted) > audio_device_match(current, wanted);
}

}  // namespace ndogs
