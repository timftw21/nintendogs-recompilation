#include "system/input_script.h"


#include "common/file.h"
#include "system/audio_wav.h"
#include "system/devices.h"
#include "system/mic.h"
#include "system/machine.h"

namespace ndogs {

InputScript parse_input_script(const std::string& file) {
    const std::vector<u8> bytes = read_file(utf8_path(file));
    try {
        return input_script::parse(std::string(bytes.begin(), bytes.end()), file);
    } catch (const std::runtime_error& e) {
        throw Failure(e.what());
    }
}

// Applies the events due now: (frame, line) with frame counted as the script counts it (scanlines 192-262 belong to the frame whose VBlank they follow).
void input_script_line(Machine& m, u32 line) {
    InputScript* s = m.script.get();
    if (!s) return;
    const u64 frame = line >= 192 ? m.frames : m.frames + 1;
    while (m.script_mic_next < s->mic_events.size()) {
        const input_script::MicEvent& e = s->mic_events[m.script_mic_next];
        if (e.frame > frame || (e.frame == frame && e.line > line)) break;
        ++m.script_mic_next;
        if (e.blow) {
            m.mic->play_blow(m.now, e.frames * kCyclesPerFrame, e.gain);
        } else {
            auto clip = std::make_shared<MicClip>();
            if (!read_wav_mono(utf8_path(e.file), clip->samples, clip->rate)) throw Failure(std::format("{}: the clip '{}' is not a 16-bit PCM WAV (mono or stereo)", s->file, e.file));
            m.mic->play_clip(m.now, std::move(clip), e.gain);
        }
        m.note_change();
    }
    while (m.script_next < s->events.size()) {
        const input_script::Event& e = s->events[m.script_next];
        if (e.frame > frame || (e.frame == frame && e.line > line)) break;
        ++m.script_next;
        const u16 old_keys = m.keyinput;
        const bool old_lid = (m.extkeyin & 0x80) != 0;
        m.keyinput = e.keys;
        m.extkeyin = static_cast<u16>((e.ext & 3) | 0x3C | (e.pen ? 0 : 0x40) | (e.lid_closed ? 0x80 : 0));   // EXTKEYIN: X, Y, the unused bits 2-5 high, the pen (bit 6: 0 down), the hinge (bit 7: 1 closed)
        if (e.pen) {
            m.a7->touch_down = true;
            m.a7->touch_x = static_cast<u16>(e.pen_x * 16);   // the synthesised calibration is exact: 16 readings a pixel (firmware.h), as melonDS's firmware has it
            m.a7->touch_y = static_cast<u16>(e.pen_y * 16);
        } else {
            m.a7->touch_down = false;
        }
        // The key interrupt (GBATEK, DS Keypad Input, KEYCNT): bit 14 enables it, bit 15 selects "all selected keys" (AND) over "any" (OR).
        if (e.keys != old_keys)
            for (int cpu = 0; cpu < 2; ++cpu) {
                const u16 cnt = m.keycnt[cpu];
                if (!(cnt & 0x4000)) continue;
                const u16 mask = cnt & 0x3FF, pressed = static_cast<u16>(~e.keys & 0x3FF);
                if ((cnt & 0x8000) ? (mask && (pressed & mask) == mask) : (pressed & mask) != 0) m.raise(cpu, irq::Keypad);
            }
        if (old_lid && !e.lid_closed) m.raise(1, irq::Lid);   // the lid opened (ARM7 interrupt 22)
        ++m.script_applied;
        m.note_change();
    }
}

}  // namespace ndogs
