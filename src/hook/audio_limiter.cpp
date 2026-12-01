#include "hook/audio_limiter.h"

#include "common/compatibility.h"
#include "common/log.h"
#include "hook/patch.h"

#include <windows.h>
#include <initguid.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>

#include <cmath>
#include <cstdint>
#include <cstring>

namespace gmhfr {
namespace {

// Vtable slots.
constexpr int kClientInitialize = 3, kClientGetService = 14;
constexpr int kRenderGetBuffer = 3, kRenderReleaseBuffer = 4;

using DirectSoundCreate8Fn = HRESULT(WINAPI*)(const GUID*, void**, IUnknown*);
using InitializeFn = HRESULT(STDMETHODCALLTYPE*)(IAudioClient*, AUDCLNT_SHAREMODE, DWORD, REFERENCE_TIME,
                                                 REFERENCE_TIME, const WAVEFORMATEX*, const GUID*);
using GetServiceFn = HRESULT(STDMETHODCALLTYPE*)(IAudioClient*, REFIID, void**);
using GetBufferFn = HRESULT(STDMETHODCALLTYPE*)(IAudioRenderClient*, UINT32, BYTE**);
using ReleaseBufferFn = HRESULT(STDMETHODCALLTYPE*)(IAudioRenderClient*, UINT32, DWORD);

DirectSoundCreate8Fn g_create = nullptr;
InitializeFn g_initialize = nullptr;
GetServiceFn g_getService = nullptr;
GetBufferFn g_getBuffer = nullptr;
ReleaseBufferFn g_releaseBuffer = nullptr;
bool g_prepared = false;

float g_ceiling = 0.89f;
double g_releaseMs = 150.0;

// Streams: the game opens a handful (DirectSound mix, music, movies).
struct Stream {
    void* client = nullptr;  // IAudioClient
    void* render = nullptr;  // IAudioRenderClient
    int channels = 0, rate = 0;
    bool isFloat = false;
    BYTE* buffer = nullptr;  // from the last GetBuffer
    float gain = 1.0f;
    int hold = 0;
    float release = 0.0f;    // per-sample recovery coefficient
    int holdSamples = 0;
    float minGain = 1.0f;    // deepest reduction since the last log
    float inPeak = 0.0f;     // highest input sample since the last log
    long long frames = 0;    // frames since the last log
    int index = 0;
    float outPeak = 0.0f;    // peak of the last processed block, after the limiter
    ULONGLONG outTick = 0;   // when that block was processed (ms)
};
int g_nextIndex = 0;
constexpr int kMaxStreams = 32;
Stream g_streams[kMaxStreams];
CRITICAL_SECTION g_lock;

Stream* FindByClient(void* c) {
    for (Stream& s : g_streams)
        if (s.client == c) return &s;
    return nullptr;
}
Stream* FindByRender(void* r) {
    for (Stream& s : g_streams)
        if (r != nullptr && s.render == r) return &s;
    return nullptr;
}

bool IsFloatFormat(const WAVEFORMATEX* f) {
    if (f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return f->wBitsPerSample == 32;
    if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE && f->cbSize >= 22) {
        const auto* x = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(f);
        return x->SubFormat.Data1 == WAVE_FORMAT_IEEE_FLOAT && f->wBitsPerSample == 32;
    }
    return false;
}

HRESULT STDMETHODCALLTYPE HookInitialize(IAudioClient* self, AUDCLNT_SHAREMODE mode, DWORD flags,
                                         REFERENCE_TIME duration, REFERENCE_TIME period, const WAVEFORMATEX* fmt,
                                         const GUID* session) {
    const HRESULT hr = g_initialize(self, mode, flags, duration, period, fmt, session);
    if (SUCCEEDED(hr) && fmt != nullptr) {
        EnterCriticalSection(&g_lock);
        Stream* s = FindByClient(self);
        if (s == nullptr) s = FindByClient(nullptr);
        if (s != nullptr) {
            *s = Stream{};
            s->client = self;
            s->channels = fmt->nChannels;
            s->rate = static_cast<int>(fmt->nSamplesPerSec);
            s->isFloat = IsFloatFormat(fmt);
            s->release = static_cast<float>(1.0 - std::exp(-1000.0 / (g_releaseMs * fmt->nSamplesPerSec)));
            s->holdSamples = static_cast<int>(fmt->nSamplesPerSec / 100); // 10 ms
            s->index = ++g_nextIndex;
        }
        LeaveCriticalSection(&g_lock);
        Log("audio: stream %d: %lu Hz, %u ch, %u-bit %s%s", g_nextIndex, fmt->nSamplesPerSec, fmt->nChannels, fmt->wBitsPerSample,
            IsFloatFormat(fmt) ? "float" : "integer", IsFloatFormat(fmt) ? " (limited)" : " (left as is)");
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE HookGetService(IAudioClient* self, REFIID riid, void** out) {
    const HRESULT hr = g_getService(self, riid, out);
    if (SUCCEEDED(hr) && out != nullptr && *out != nullptr && IsEqualIID(riid, __uuidof(IAudioRenderClient))) {
        EnterCriticalSection(&g_lock);
        if (Stream* s = FindByClient(self)) s->render = *out;
        LeaveCriticalSection(&g_lock);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE HookGetBuffer(IAudioRenderClient* self, UINT32 frames, BYTE** data) {
    const HRESULT hr = g_getBuffer(self, frames, data);
    if (SUCCEEDED(hr) && data != nullptr) {
        EnterCriticalSection(&g_lock);
        if (Stream* s = FindByRender(self)) s->buffer = *data;
        LeaveCriticalSection(&g_lock);
    }
    return hr;
}

void Limit(Stream& s, float* x, UINT32 frames) {
    const int ch = s.channels;
    float g = s.gain;
    // The streams are added together after this process (PipeWire), so each
    // one gets the room the others leave: ceiling minus what the other active
    // streams just played (never less than 30% of the ceiling).
    const ULONGLONG now = GetTickCount64();
    float others = 0.0f;
    for (const Stream& o : g_streams)
        if (&o != &s && o.client != nullptr && now - o.outTick < 60) others += o.outPeak;
    const float ceiling = std::fmax(g_ceiling * 0.3f, g_ceiling - others);
    float outPeak = 0.0f;
    for (UINT32 i = 0; i < frames; ++i) {
        float* f = x + static_cast<std::size_t>(i) * ch;
        float peak = 0.0f;
        for (int c = 0; c < ch; ++c) peak = std::fmax(peak, std::fabs(f[c]));
        if (peak > s.inPeak) s.inPeak = peak;
        const float target = peak > ceiling ? ceiling / peak : 1.0f;
        if (target < g) { // attack at once: this sample cannot exceed the ceiling
            g = target;
            s.hold = s.holdSamples;
        } else if (s.hold > 0) {
            --s.hold;
        } else {
            g += (target - g) * s.release;
        }
        if (g < 1.0f)
            for (int c = 0; c < ch; ++c) f[c] *= g;
        if (g < s.minGain) s.minGain = g;
        outPeak = std::fmax(outPeak, peak * g);
    }
    s.gain = g;
    s.outPeak = outPeak;
    s.outTick = now;
    // Every ~5 s of audio: how loud this stream got and how much was taken off.
    s.frames += frames;
    if (s.frames >= 5LL * s.rate) {
        if (s.inPeak > 0.0f)
            Log("audio: stream %d peak %+.1f dBFS, reduced up to %.1f dB", s.index, 20.0 * std::log10(s.inPeak),
                -20.0 * std::log10(s.minGain));
        s.frames = 0;
        s.inPeak = 0.0f;
        s.minGain = 1.0f;
    }
}

HRESULT STDMETHODCALLTYPE HookReleaseBuffer(IAudioRenderClient* self, UINT32 frames, DWORD flags) {
    EnterCriticalSection(&g_lock);
    Stream* s = FindByRender(self);
    if (s != nullptr && s->buffer != nullptr && s->isFloat && frames > 0 && s->channels > 0 &&
        (flags & AUDCLNT_BUFFERFLAGS_SILENT) == 0)
        Limit(*s, reinterpret_cast<float*>(s->buffer), frames);
    if (s != nullptr) s->buffer = nullptr;
    LeaveCriticalSection(&g_lock);
    return g_releaseBuffer(self, frames, flags);
}

bool PatchSlot(void** vtbl, int slot, void* hook, void** original) {
    DWORD old = 0;
    if (!VirtualProtect(&vtbl[slot], sizeof(void*), PAGE_READWRITE, &old)) return false;
    if (vtbl[slot] != hook) {
        *original = vtbl[slot];
        vtbl[slot] = hook;
    }
    VirtualProtect(&vtbl[slot], sizeof(void*), old, &old);
    return true;
}

// Opens a temporary shared-mode stream on the default output to reach the
// WASAPI implementation's vtables (shared by every stream in the process).
void PrepareHooks() {
    if (g_prepared) return;
    g_prepared = true;
    const HRESULT co = CoInitialize(nullptr);
    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    IAudioClient* client = nullptr;
    IAudioRenderClient* render = nullptr;
    WAVEFORMATEX* mix = nullptr;
    bool ok = SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                         __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator))) &&
              SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) &&
              SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                         reinterpret_cast<void**>(&client))) &&
              SUCCEEDED(client->GetMixFormat(&mix)) &&
              SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, mix, nullptr)) &&
              SUCCEEDED(client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&render)));
    if (ok) {
        void** cv = *reinterpret_cast<void***>(client);
        void** rv = *reinterpret_cast<void***>(render);
        ok = PatchSlot(cv, kClientInitialize, reinterpret_cast<void*>(&HookInitialize),
                       reinterpret_cast<void**>(&g_initialize)) &&
             PatchSlot(cv, kClientGetService, reinterpret_cast<void*>(&HookGetService),
                       reinterpret_cast<void**>(&g_getService)) &&
             PatchSlot(rv, kRenderGetBuffer, reinterpret_cast<void*>(&HookGetBuffer),
                       reinterpret_cast<void**>(&g_getBuffer)) &&
             PatchSlot(rv, kRenderReleaseBuffer, reinterpret_cast<void*>(&HookReleaseBuffer),
                       reinterpret_cast<void**>(&g_releaseBuffer));
    }
    if (render) render->Release();
    if (client) client->Release();
    if (mix) CoTaskMemFree(mix);
    if (device) device->Release();
    if (enumerator) enumerator->Release();
    if (co == S_OK || co == S_FALSE) CoUninitialize();
    Log("audio: %s", ok ? "limiter ready (ceiling and release from [audio])" : "WASAPI not reachable, limiter off");
}

HRESULT WINAPI HookDirectSoundCreate8(const GUID* device, void** out, IUnknown* outer) {
    PrepareHooks();
    return g_create(device, out, outer);
}

} // namespace

bool InstallAudioLimiter(const Config& config) {
    if (!config.audioLimiter) return true;
    InitializeCriticalSection(&g_lock);
    g_ceiling = static_cast<float>(std::pow(10.0, config.audioCeilingDb / 20.0));
    g_releaseMs = config.audioReleaseMs;
    auto* slot = reinterpret_cast<DirectSoundCreate8Fn*>(addr::kDirectSoundCreate8Iat);
    if (*slot == nullptr) return false;
    g_create = *slot;
    const DirectSoundCreate8Fn hook = &HookDirectSoundCreate8;
    return WriteCode(addr::kDirectSoundCreate8Iat, &hook, sizeof(hook));
}

} // namespace gmhfr
