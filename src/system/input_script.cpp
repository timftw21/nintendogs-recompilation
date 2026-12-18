#include "system/input_script.h"

#include "common/file.h"
#include "system/audio_wav.h"
#include "system/devices.h"
#include "system/mic.h"
#include "system/machine.h"

namespace ndogs {

InputScript parse_input_script(const std::string& file) {
    const std::vector<u8> bytes = read_file(utf8_path(file), input_script::kMaxScriptBytes);
    try {
        return input_script::parse(std::string(bytes.begin(), bytes.end()), file);
    } catch (const std::runtime_error& e) {
        throw Failure(e.what());
    }
}

void install_input_script(Machine& m, InputScript script) {
    m.script_clips.clear();
    m.script_clips.reserve(script.mic_events.size());
    for (const auto& e : script.mic_events) {
        std::shared_ptr<MicClip> clip;
        if (!e.blow) {
            clip = std::make_shared<MicClip>();
            if (!read_wav_mono(utf8_path(e.file), clip->samples, clip->rate)) fail("{}: invalid 16-bit PCM clip '{}'", script.file, e.file);
        }
        m.script_clips.push_back(std::move(clip));
    }
    m.script = std::make_unique<InputScript>(std::move(script));
    m.script_next = m.script_mic_next = m.script_applied = 0;
}

// Applies the events due now: (frame, line) with frame counted as the script counts it (scanlines 192-262 belong to the frame whose VBlank they follow).
void input_script_line(Machine& m, u32 line) {
    InputScript* s = m.script.get();
    if (!s) return;
    const u64 frame = line >= kVisibleLines ? m.frames : m.frames + 1;
    while (m.script_mic_next < s->mic_events.size()) {
        const input_script::MicEvent& e = s->mic_events[m.script_mic_next];
        if (e.frame > frame || (e.frame == frame && e.line > line)) break;
        if (e.blow) {
            m.mic->play_blow(m.now, e.frames * kCyclesPerFrame, e.gain);
        } else {
            m.mic->play_clip(m.now, m.script_clips[m.script_mic_next], e.gain);
        }
        ++m.script_mic_next;
        m.note_change();
    }
    while (m.script_next < s->events.size()) {
        const input_script::Event& e = s->events[m.script_next];
        if (e.frame > frame || (e.frame == frame && e.line > line)) break;
        ++m.script_next;
        m.set_buttons(e.keys, e.ext, e.lid_closed);
        m.extkeyin = static_cast<u16>((m.extkeyin & ~0x40) | (e.pen ? 0 : 0x40));
        touch_set_position(m, e.pen, static_cast<float>(e.pen_x), static_cast<float>(e.pen_y));
        ++m.script_applied;
    }
}

}  // namespace ndogs
