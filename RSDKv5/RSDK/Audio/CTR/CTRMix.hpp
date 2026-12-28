#pragma once

// The 3DS's mixing loops: ProcessAudioMixing's in integers. A sound costs a few cycles a sample where the float ones took
// tens, and the mixer runs over the game on its core. Checked against the float loops by tools/mixer-test/run.sh (no more
// than one step of the 16 bits apart for each sound mixed).

namespace CtrMix
{

enum { GAIN_BITS = 14, GAIN_ONE = 1 << GAIN_BITS, SPEED_ONE = 1 << 16 };

// Up to just under 2: a 16-bit sample, or the difference of two, times it still fits
inline int32 Gain(float volume)
{
    const float g = volume * GAIN_ONE;
    return g >= 32767.0f ? 32767 : g <= -32767.0f ? -32767 : (int32)g;
}

inline int16 Clamp(int32 v) { return (int16)(v > 0x7FFF ? 0x7FFF : v < -0x7FFF ? -0x7FFF : v); }

// `frames` stereo frames of one mono sound added to `out`, for a stretch that does not reach the sound's end.
inline void Mono(int16 *out, const int16 *in, int32 frames, int32 gainL, int32 gainR)
{
    if (gainL == gainR) {
        for (int32 i = 0; i < frames; ++i, out += 2) {
            const int32 v = (in[i] * gainL) >> GAIN_BITS;
            out[0]        = Clamp(out[0] + v);
            out[1]        = Clamp(out[1] + v);
        }
        return;
    }
    for (int32 i = 0; i < frames; ++i, out += 2) {
        const int32 s = in[i];
        out[0]        = Clamp(out[0] + ((s * gainL) >> GAIN_BITS));
        out[1]        = Clamp(out[1] + ((s * gainR) >> GAIN_BITS));
    }
}

inline void Stereo(int16 *out, const int16 *in, int32 frames, int32 gainL, int32 gainR)
{
    for (int32 i = 0; i < frames; ++i, out += 2, in += 2) {
        out[0] = Clamp(out[0] + ((in[0] * gainL) >> GAIN_BITS));
        out[1] = Clamp(out[1] + ((in[1] * gainR) >> GAIN_BITS));
    }
}

// A sound effect at any speed. False when it ended (no loop).
inline bool Sfx(int16 *out, int32 frames, const int16 *samples, int32 &pos, int32 length, uint32 loop, int32 speed, int32 gainL, int32 gainR)
{
    uint32 fraction = 0;
    while (frames > 0) {
        if (speed == SPEED_ONE) {
            int32 n = length - pos;
            n       = n < 1 ? 1 : n > frames ? frames : n;
            if (samples && (gainL | gainR))
                Mono(out, samples + pos, n, gainL, gainR);
            out += n * 2;
            frames -= n;
            pos += n;
        }
        else {
            const int32 end = length;
            do {
                if (samples) {
                    const int16 *in = samples + pos;
                    const int32 s   = in[0] + (((in[1] - in[0]) * (int32)(fraction >> 6)) >> 10);
                    out[0]          = Clamp(out[0] + ((s * gainL) >> GAIN_BITS));
                    out[1]          = Clamp(out[1] + ((s * gainR) >> GAIN_BITS));
                }
                out += 2;
                fraction += speed;
                pos += (int32)(fraction >> 16);
                fraction &= 0xFFFF;
            } while (--frames > 0 && pos < end);
        }
        if (pos >= length) {
            if (loop == (uint32)-1)
                return false;
            pos += (int32)loop - length;
        }
    }
    return true;
}

} // namespace CtrMix
