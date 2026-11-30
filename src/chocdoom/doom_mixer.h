// Mixes Doom's sound effects and music into Canon's playback ring (48 kHz, 16-bit, stereo).
// No camera or Doom dependencies, so it can be tested on a computer.
//
// Three tasks use this: the game starts and stops effects, the music task fills the music
// buffer, and the mixer task calls ring_service() every 10 ms.

#ifndef DOOM_MIXER_H
#define DOOM_MIXER_H
#include <stdint.h>

#define MIX_RATE 48000
#define MIX_CHANNELS 8
#define MIX_BLOCK 480                  // frames, 10 ms
#define MUSIC_FRAMES 65536             // must be a power of two; about 1.4 s
#define MIX_LEAD_MS 100                // 75 is clean on the camera, 50 is not
#define MIX_CLEAR_MS 300

// keeps the compiler from moving writes across the moment another task may look at them
#define MIX_BARRIER() __sync_synchronize()

// ---------------------------------------------------------------- effects

struct mix_channel
{
    const uint8_t *data; // unsigned 8-bit samples
    uint32_t length;     // how many
    uint32_t step;       // 16.16 samples per output frame
    uint32_t pos, frac;  // owned by the mixer while active
    volatile int vol;    // 0..127
    volatile int active;
};

static struct mix_channel mix_ch[MIX_CHANNELS];

static void mix_stop(int c)
{
    if (c >= 0 && c < MIX_CHANNELS) mix_ch[c].active = 0;
}

static int mix_playing(int c)
{
    return c >= 0 && c < MIX_CHANNELS && mix_ch[c].active;
}

static void mix_volume(int c, int vol)
{
    if (c >= 0 && c < MIX_CHANNELS) mix_ch[c].vol = vol < 0 ? 0 : vol > 127 ? 127 : vol;
}

// lump: a Doom DS* sound. Returns 0 if it isn't one.
static int mix_start(int c, const uint8_t *lump, uint32_t lump_len, int vol)
{
    if (c < 0 || c >= MIX_CHANNELS || lump_len < 8) return 0;
    uint32_t kind = lump[0] | lump[1] << 8;
    uint32_t rate = lump[2] | lump[3] << 8;
    uint32_t count = lump[4] | lump[5] << 8 | lump[6] << 16 | (uint32_t)lump[7] << 24;
    if (kind != 3 || rate < 4000 || rate > 48000 || count > lump_len - 8 || count <= 48) return 0;
    struct mix_channel *m = &mix_ch[c];
    m->active = 0;
    MIX_BARRIER();
    m->data = lump + 8 + 16; // the format pads both ends with 16 samples
    m->length = count - 32;
    m->step = (rate << 16) / MIX_RATE;
    m->pos = m->frac = 0;
    mix_volume(c, vol);
    MIX_BARRIER();
    m->active = 1;
    return 1;
}

// ---------------------------------------------------------------- music

static int16_t *music_buf = 0;           // MUSIC_FRAMES mono samples, 0 if there was no memory
static volatile uint32_t music_in = 0;   // written by the music task
static volatile uint32_t music_out = 0;  // written by the mixer
static volatile int music_drop = 0;      // music task sets it; the mixer empties the buffer and clears it
static volatile int music_gain = 160;    // 256 = as recorded
static volatile uint32_t music_gaps = 0; // frames that had no music ready while some was expected
static volatile int music_expected = 0;

static uint32_t music_space() { return MUSIC_FRAMES - (music_in - music_out); }

// stereo frames in, mono kept; n must not be more than music_space()
static void music_put(const int16_t *stereo, uint32_t n)
{
    uint32_t in = music_in;
    for (uint32_t i = 0; i < n; i++)
        music_buf[(in + i) & (MUSIC_FRAMES - 1)] = (int16_t)(((int)stereo[2 * i] + stereo[2 * i + 1]) / 2);
    MIX_BARRIER();
    music_in = in + n;
}

// ---------------------------------------------------------------- mixing

static int32_t mix_acc[MIX_BLOCK];

// loud peaks are rounded off instead of wrapping round or being chopped flat
static int mix_limit(int32_t x)
{
    int32_t a = x < 0 ? -x : x;
    if (a > 20000)
    {
        int32_t over = a - 20000;
        a = 20000 + (int32_t)((int64_t)over * 12700 / (over + 12700));
    }
    return x < 0 ? -a : a;
}

// makes n (at most MIX_BLOCK) frames in mix_acc
static void mix_block(uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) mix_acc[i] = 0;

    if (music_buf)
    {
        uint32_t out = music_out, have = music_in - out;
        MIX_BARRIER();
        int drop = music_drop;
        uint32_t take = have < n ? have : n;
        int gain = music_gain;
        for (uint32_t i = 0; i < take; i++)
        {
            int32_t v = music_buf[(out + i) & (MUSIC_FRAMES - 1)] * gain / 256;
            if (drop) v = v * (int32_t)(take - i) / (int32_t)take; // fade instead of a click
            mix_acc[i] = v;
        }
        if (music_expected && !drop) music_gaps += n - take;
        MIX_BARRIER();
        if (drop)
        {
            music_out = music_in;
            MIX_BARRIER();
            music_drop = 0;
        }
        else music_out = out + take;
    }

    for (int c = 0; c < MIX_CHANNELS; c++)
    {
        struct mix_channel *m = &mix_ch[c];
        if (!m->active) continue;
        MIX_BARRIER();
        const uint8_t *d = m->data;
        uint32_t len = m->length, pos = m->pos, frac = m->frac, step = m->step;
        int vol = m->vol;
        uint32_t i = 0;
        for (; i < n && pos < len; i++)
        {
            int a = d[pos] - 128;
            int b = pos + 1 < len ? d[pos + 1] - 128 : 0;
            int v = a * 256 + (b - a) * (int)(frac >> 8); // straight line between samples
            mix_acc[i] += v * vol / 100;
            frac += step;
            pos += frac >> 16;
            frac &= 65535;
        }
        m->pos = pos;
        m->frac = frac;
        if (pos >= len) m->active = 0;
    }
}

// ---------------------------------------------------------------- the ring

static uint8_t *ring_base = 0;
static uint32_t ring_bytes = 0, ring_last = 0, ring_played = 0, ring_written = 0, ring_cleared = 0;
static volatile uint32_t ring_late = 0;

static void ring_start(void *base, uint32_t bytes)
{
    ring_base = base;
    ring_bytes = bytes;
    ring_last = ring_played = ring_written = ring_cleared = 0;
}

// play_off: how far into the ring the player is
static void ring_service(uint32_t play_off)
{
    if (!ring_base || play_off >= ring_bytes) return;
    play_off &= ~3u;
    uint32_t moved = play_off >= ring_last ? play_off - ring_last : play_off + ring_bytes - ring_last;
    ring_last = play_off;
    ring_played += moved;
    if (ring_played >= ring_bytes * 4096u) // whole trips round the ring, so positions don't change
    {
        ring_played -= ring_bytes * 4096u;
        ring_written -= ring_bytes * 4096u;
        ring_cleared -= ring_bytes * 4096u;
    }
    if ((int32_t)(ring_written - ring_played) < 0) { ring_written = ring_played; ring_late++; }
    if ((int32_t)(ring_cleared - ring_written) < 0) ring_cleared = ring_written;

    // silence first, so if the mixer is ever held up you hear a gap, not old sound
    uint32_t clear_to = ring_played + MIX_CLEAR_MS * (MIX_RATE / 1000) * 4;
    for (; (int32_t)(clear_to - ring_cleared) >= 4; ring_cleared += 4)
        *(uint32_t *)(ring_base + ring_cleared % ring_bytes) = 0;

    uint32_t want = ring_played + MIX_LEAD_MS * (MIX_RATE / 1000) * 4;
    while ((int32_t)(want - ring_written) >= 4)
    {
        uint32_t n = (want - ring_written) / 4;
        if (n > MIX_BLOCK) n = MIX_BLOCK;
        mix_block(n);
        for (uint32_t i = 0; i < n; i++, ring_written += 4)
        {
            uint16_t v = (uint16_t)(int16_t)mix_limit(mix_acc[i]);
            *(uint32_t *)(ring_base + ring_written % ring_bytes) = (uint32_t)v << 16 | v;
        }
    }
}

#endif
