#pragma once

#include "common/config.h"

namespace gmhfr {

// Limiter on the game's mixed sound. The stock mix peaks about 15 dB above
// full scale when many sounds play at once; the overshoot survives Wine's and
// PipeWire's float mixing and is clipped by the conversion to the sound card's
// format, which is the "crunchy" sound. DirectSound (and the DirectShow music
// renderer) write their mix into WASAPI render buffers in this process; the
// limiter scales each buffer in place at IAudioRenderClient::ReleaseBuffer:
// gain drops at once on a peak above the ceiling (so nothing clips), holds for
// 10 ms and recovers over release_ms. No look-ahead, so no added latency.
// The streams (effects mix, music, ...) are summed after this process, so each
// stream's ceiling is lowered by what the other active streams just played.
// The WASAPI vtables are found when the game calls DirectSoundCreate8.
bool InstallAudioLimiter(const Config& config);

} // namespace gmhfr
