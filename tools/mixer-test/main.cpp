// The 3DS's integer mixing loops (RSDK/Audio/CTR/CTRMix.hpp) against the engine's float ones, on this computer.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>
typedef int16_t int16;
typedef int32_t int32;
typedef uint32_t uint32;
#include "../../RSDKv5/RSDK/Audio/CTR/CTRMix.hpp"

#define CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
#define ADD(x, y) CLAMP((int32)x + (int32)y, -0x7FFF, 0x7FFF)

// ProcessAudioMixing's CHANNEL_SFX (Audio.cpp)
static bool FloatSfx(int16 *out, int32 frames, const int16 *samples, int32 &pos, int32 length, uint32 loop, int32 speed, float panL, float panR)
{
    uint32 fraction = 0;
    const int16 *in = samples + pos;
    for (; frames > 0; --frames) {
        const int16 s = (in[1] - in[0]) * ((fraction / 0x40) / 1024.0f) + in[0];
        fraction += speed;
        in += fraction >> 16;
        pos += fraction >> 16;
        fraction &= 0xFFFF;
        out[0] = ADD(out[0], s * panL);
        out[1] = ADD(out[1], s * panR);
        out += 2;
        if (pos >= length) {
            if (loop == (uint32)-1)
                return false;
            pos += (int32)loop - length;
            in = samples + pos;
        }
    }
    return true;
}

int main()
{
    srand(1);
    int worst = 0, wrong = 0;
    for (int test = 0; test < 20000; ++test) {
        const int32 length = 1 + rand() % 4000, frames = 1 + rand() % 2646;
        std::vector<int16> in(length + 16), base(frames * 2);
        for (auto &v : in) v = (int16)((rand() % 65535) - 32767);
        for (auto &v : base) v = (int16)((rand() % 40000) - 20000);
        std::vector<int16> a = base, b = base;
        const float l = (rand() % 1001) / 1000.0f, r = rand() % 3 ? (rand() % 1001) / 1000.0f : l;
        const uint32 loop = rand() % 2 ? (uint32)-1 : (uint32)(rand() % length);
        const int32 speed = rand() % 2 ? 0x10000 : 0x4000 + rand() % 0x20000;
        int32 pa = rand() % length, pb = pa;
        const bool ea = FloatSfx(a.data(), frames, in.data(), pa, length, loop, speed, l, r);
        const bool eb = CtrMix::Sfx(b.data(), frames, in.data(), pb, length, loop, speed, CtrMix::Gain(l), CtrMix::Gain(r));
        wrong += ea != eb || pa != pb;
        for (size_t i = 0; i < a.size(); ++i) {
            const int d = abs(a[i] - b[i]);
            worst       = d > worst ? d : worst;
        }
    }
    printf("20000 sounds: %d ended or stopped elsewhere, the samples at most %d of 32767 apart\n", wrong, worst);
    return wrong || worst > 4;
}
