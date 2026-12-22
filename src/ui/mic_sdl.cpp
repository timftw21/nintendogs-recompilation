#include "ui/mic_sdl.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstring>

namespace ndogs {

namespace {

class SdlMic final : public MicBackend {
public:
    ~SdlMic() override { close(); }

    bool open(u32 rate, const std::string& device, Deliver deliver, std::string& why) override {
        why.clear();
        if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            why = SDL_GetError();
            return false;
        }
        deliver_ = std::move(deliver);
        SDL_AudioDeviceID id = SDL_AUDIO_DEVICE_DEFAULT_RECORDING;
        name_.clear();
        if (!device.empty()) {
            int count = 0, best = 0;
            SDL_AudioDeviceID* devices = SDL_GetAudioRecordingDevices(&count);
            for (int i = 0; devices && i < count; ++i)
                if (const char* n = SDL_GetAudioDeviceName(devices[i]))
                    if (const int match = audio_device_match(n, device); match > best) best = match, id = devices[i];
            SDL_free(devices);
            if (!best) {
                why = "the selected microphone is unavailable";
                return false;
            }
        }
        SDL_AudioSpec spec{};
        spec.format = SDL_AUDIO_F32;
        spec.channels = 1;
        spec.freq = static_cast<int>(rate);
        stream_ = SDL_OpenAudioDeviceStream(id, &spec, &SdlMic::callback, this);
        if (!stream_) {
            why = SDL_GetError();
            return false;
        }
        if (const char* n = SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(stream_))) name_ = n;
        if (!SDL_ResumeAudioStreamDevice(stream_)) {
            why = SDL_GetError();
            close();
            return false;
        }
        return true;
    }

    void close() override {
        if (stream_) {
            SDL_DestroyAudioStream(stream_);   // stops the callback before it returns
            stream_ = nullptr;
        }
    }

    std::string device_name() const override { return name_; }
    u32 device_id() const override { return stream_ ? SDL_GetAudioStreamDevice(stream_) : 0; }

private:
    static void SDLCALL callback(void* user, SDL_AudioStream* stream, int additional, int) {
        SdlMic& self = *static_cast<SdlMic*>(user);
        float buffer[512];
        int available = SDL_GetAudioStreamAvailable(stream);
        (void)additional;
        while (available > 0) {
            const int got = SDL_GetAudioStreamData(stream, buffer, static_cast<int>(std::min<size_t>(sizeof buffer, static_cast<size_t>(available))));
            if (got <= 0) break;
            self.deliver_(buffer, static_cast<size_t>(got) / sizeof(float));
            available -= got;
        }
    }

    SDL_AudioStream* stream_ = nullptr;
    Deliver deliver_;
    std::string name_;
};

}  // namespace

std::unique_ptr<MicBackend> make_sdl_mic_backend() { return std::make_unique<SdlMic>(); }

void mic_device_event(MicCapture& mic, const SDL_AudioDeviceEvent& event) {
    if (!event.recording || (event.type != SDL_EVENT_AUDIO_DEVICE_ADDED && event.type != SDL_EVENT_AUDIO_DEVICE_REMOVED)) return;
    AudioDeviceChange change;
    change.added = event.type == SDL_EVENT_AUDIO_DEVICE_ADDED;
    change.in_use = event.which && event.which == mic.device_id();
    const char* name = change.added ? SDL_GetAudioDeviceName(event.which) : nullptr;
    change.name = name ? name : "";
    mic.device_changed(change);
}

}  // namespace ndogs
