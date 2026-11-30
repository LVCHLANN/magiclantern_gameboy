// Sound effects and music for the Canon 200D, firmware 1.0.1 only.
//
// Canon's WAV player is asked to play a "file" that doesn't exist: path L:/LIVE.WAV, served by the
// live_* functions below through a spare slot in the player's table of file functions. Its reads do
// nothing. Instead, the mixer writes straight into the player's ring, 100 ms ahead of the play position.
//
// Music: DOOM/MUSIC/D_<name>.WAV on the card (contrib/doom_music makes them), or
// DCIM/MUSIC/MUSIC_01.WAV when a song is missing. 48 kHz, 16-bit, stereo.
//
// Skipped when the camera is already using audio (video mode). MUSIC.TRY on the card marks a start
// in progress: if the camera froze while starting audio, the next boot sees it and stays silent.
// Delete MUSIC.TRY to try again.

#include <stdint.h>
#include "dryos.h"
#include "fio-ml.h"
#include "doomtype.h"
#include "i_sound.h"
#include "w_wad.h"
#include "z_zone.h"
#include "m_misc.h"
#include "deh_str.h"
#include "doom_mixer.h"

extern int call(const char *name, ...);
extern int _FIO_GetFileSize(const char *filename, uint32_t *size);
extern int _FIO_RemoveFile(const char *filename);
extern int _FIO_ReadFile(FILE *f, void *buf, size_t count);
extern void *_AllocateMemory(size_t size);
extern void dump_file(char *name, uint32_t addr, uint32_t size);
extern void sync_caches();
extern int I_GetTimeMS(void);

extern volatile int doom_running; // i_video.c
extern int musicVolume;           // s_sound.c, 0..15

volatile int music_stop = 0; // set by D_DoomLoop on quit
volatile int music_busy = 0; // 1 while Canon's player belongs to us
static volatile int audio_on = 0;

#define TRY_FILE "B:/MUSIC.TRY"
#define CANON_VOLUME 8 // of 10; Doom's sliders work on the mix
#define RD(a) (*(volatile uint32_t *)(a))
#define A_VOLUME 0xE0546DE2  // SetAudioVolumeOut(0..10)
#define A_PREPARE 0xE02800B0 // (info, 1): opens the sound device, sets up buffers
#define A_PLAY 0xE027FC00    // (info): starts playing info's file
#define A_STATUS 0xE032203E  // AprocMusicGetStatus, only reads memory: 0 idle, 1 playing
#define APROC_CNT RD(0xF98C + 24)  // audio processor "in use" counter
#define APROC_AREA RD(0xF98C + 36) // 5 (address, size) pairs, filled in once playback starts
#define AUDIO_IC RD(0x525C + 8)    // audio chip state
#define MUSIC_STRUCT RD(0x7814 + 16)
#define PLAYER 0x10A58             // +16 state (2 playing), +60 ring, +64 its size, +68 play position
#define SLOT_CHARS 0x10A60         // two path letters
#define SLOT_TABLE 0xA64D8         // two tables of six functions, then Canon's own
#define RING_SIZE 192000
#define DOOM_LO 0x16500000 // Doom's 6 MB at 0x56500000, as a physical address
#define DOOM_HI 0x16B00000

static int mus_status() { return ((int (*)(void))(A_STATUS | 1))(); }

// why there is no sound, or how it went, for MUSLOG.TXT
static void mus_note(const char *why)
{
    static char buf[200];
    int n = 0;
    while (why[n] && n < (int)sizeof(buf) - 2) { buf[n] = why[n]; n++; }
    buf[n++] = '\n';
    sync_caches();
    dump_file("MUSLOG.TXT", (uint32_t)buf, n);
}

static int ram_ok(uint32_t a)
{
    uint32_t phys = a & ~0x40000000;
    return (a & 3) == 0 && phys >= 0x1000 && phys < 0x1FFFFF00;
}

static int audio_ready()
{
    uint32_t ic = AUDIO_IC;
    return ram_ok(ic) && RD(ic + 4) == 1 && RD(ic) != 0;
}

// 1 if no Canon audio buffer overlaps Doom's memory
static int buffers_safe()
{
    uint32_t t = APROC_AREA;
    if (!ram_ok(t)) return 0;
    for (int i = 0; i < 5; i++)
    {
        uint32_t a = RD(t + i * 8) & ~0x40000000, n = RD(t + i * 8 + 4);
        if (a && n && a < DOOM_HI && a + n > DOOM_LO) return 0;
    }
    return 1;
}

static int right_firmware()
{
    static const struct { uint32_t addr; uint32_t bytes; } sig[] = {
        {A_VOLUME, 0x4604B538}, {A_STATUS, 0x200349CA}, {A_PREPARE, 0x460CB57C}, {A_PLAY, 0x4604B570},
        {0xE0321568, 0x2200B570}, {0xE0321884, 0x4FF8E92D}, {0xE0321706, 0x1000F990}, {0xE0322186, 0x4606B5F0},
        {0xE0321770, 0x4CF7B538}, {0xE0321A3C, 0x4C44B570}, {0xE0322080, 0x4604B570}, {0xE0321AB2, 0x2200B51C},
        {0xE028055C, 0xB5084896}, {0xE028052C, 0xB53848A2}, {0xE04BDB8E, 0x482AB40F}};
    for (int i = 0; i < (int)(sizeof(sig) / sizeof(sig[0])); i++)
    {
        uint32_t lo = *(volatile uint16_t *)sig[i].addr, hi = *(volatile uint16_t *)(sig[i].addr + 2);
        if (((hi << 16) | lo) != sig[i].bytes) return 0;
    }
    return 1;
}

static void wait_ms(int ms)
{
    for (; ms > 0 && !music_stop; ms -= 50) msleep(50);
}

// ---------------------------------------------------------------- the file that doesn't exist

static const uint8_t live_header[44] = {
    'R','I','F','F', 0xF0,0xFF,0xFF,0x7F, 'W','A','V','E', 'f','m','t',' ', 16,0,0,0, 1,0, 2,0,
    0x80,0xBB,0,0, 0x00,0xEE,2,0, 4,0, 16,0, 'd','a','t','a', 0xCC,0xFF,0xFF,0x7F};
static volatile int live_opens = 0, live_closes = 0;
static uint32_t live_pos = 0;

// these run inside Canon's music task: little stack, no waiting
static int live_open(const char *path, int flags, int mode) { live_opens++; live_pos = 0; return 1; }
static int live_close(int h) { live_closes++; return 0; }
static int live_read(int h, void *buf, uint32_t n)
{
    uint8_t *p = buf;
    for (uint32_t i = 0; i < n && live_pos + i < 44; i++) p[i] = live_header[live_pos + i];
    live_pos += n;
    return (int)n;
}
static uint64_t live_seek(int h, int unused, uint64_t pos, int whence) { live_pos = (uint32_t)pos; return pos; }
static int live_none() { return -1; }

// what Canon's player takes; same values its own MusicPlay command uses
struct canon_music
{
    uint8_t repeat;       // +0
    const char *path;     // +4
    uint32_t unknown;     // +8
    uint32_t gap;         // +12
    uint32_t callback;    // +16
    uint32_t size;        // +20
    void *buffer;         // +24, not read by prepare or play
    uint32_t output;      // +28, 0 = speaker
    uint32_t volume;      // +32
    uint32_t user;        // +36
};

// ---------------------------------------------------------------- music

static char want_name[12];
static volatile int want_loop = 0;
static volatile int want_seq = 0; // goes up with every change

// called by Doom when it wants a song
void doom_music_want(const char *name, int looping)
{
    int n = 0;
    for (; name[n] && n < (int)sizeof(want_name) - 1; n++)
    {
        char c = name[n];
        want_name[n] = (c >= 'a' && c <= 'z') ? c - 32 : c;
    }
    want_name[n] = 0;
    want_loop = looping;
    want_seq++;
}

static char song_path[64];

// finds the file for the wanted song; 0 if there is none
static int find_song()
{
    uint32_t size = 0;
    int n = 0;
    for (const char *d = "B:/DOOM/MUSIC/D_"; *d; d++) song_path[n++] = *d;
    for (int i = 0; i < (int)sizeof(want_name) && want_name[i]; i++) song_path[n++] = want_name[i];
    for (const char *e = ".WAV"; *e; e++) song_path[n++] = *e;
    song_path[n] = 0;
    if (_FIO_GetFileSize(song_path, &size) == 0 && size > 44) return 1;
    n = 0;
    for (const char *f = "B:/DCIM/MUSIC/MUSIC_01.WAV"; *f; f++) song_path[n++] = *f;
    song_path[n] = 0;
    return _FIO_GetFileSize(song_path, &size) == 0 && size > 44;
}

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

// bytes of sound in the WAV, 0 if it isn't the one format that's supported
static uint32_t check_wav(const uint8_t *h)
{
    if (le32(h) != 0x46464952 || le32(h + 8) != 0x45564157 || le32(h + 12) != 0x20746D66 || le32(h + 16) != 16) return 0;
    if (le32(h + 20) != 0x00020001 || le32(h + 24) != MIX_RATE || (le32(h + 32) >> 16) != 16) return 0;
    if (le32(h + 36) != 0x61746164) return 0;
    return le32(h + 40) & ~3u;
}

#define IO_BYTES 16384
static uint8_t *io_buf = 0;           // through the uncached view, for the card's DMA
static volatile int reader_done = 1;

// keeps about 1.4 s of music ready; never touches Canon's player
static void music_reader_task()
{
    FILE *f = 0;
    uint32_t left = 0, total = 0;
    int seq = 0;
    while (!music_stop)
    {
        if (seq != want_seq)
        {
            seq = want_seq;
            music_expected = 0;
            if (f) { FIO_CloseFile(f); f = 0; }
            music_drop = 1; // the mixer fades out and empties the buffer
            for (int t = 0; t < 500 && music_drop && audio_on && !music_stop; t += 10) msleep(10);
            if (!audio_on) break;
            if (!find_song() || seq != want_seq) continue;
            f = FIO_OpenFile(song_path, O_RDONLY | O_SYNC);
            if (!f) continue;
            total = _FIO_ReadFile(f, io_buf, 44) == 44 ? check_wav(io_buf) : 0;
            left = total;
            if (!total) { FIO_CloseFile(f); f = 0; continue; }
        }
        if (f && left < 4)
        {
            if (want_loop && seq == want_seq) { FIO_SeekSkipFile(f, 44, SEEK_SET); left = total; }
            else { FIO_CloseFile(f); f = 0; music_expected = 0; }
        }
        uint32_t chunk = left < IO_BYTES ? left : IO_BYTES;
        if (f && music_space() >= chunk / 4)
        {
            int got = _FIO_ReadFile(f, io_buf, chunk);
            if (got < 4) { left = 0; continue; }
            music_put((const int16_t *)io_buf, got / 4);
            left -= (uint32_t)got & ~3u;
            if ((uint32_t)got & 3) left = 0;
            music_expected = 1;
        }
        else msleep(20);
    }
    music_expected = 0;
    if (f) FIO_CloseFile(f);
    reader_done = 1;
}

// ---------------------------------------------------------------- the player and the mixer

static volatile int mixing = 0, mixer_done = 1;
static uint32_t the_ring = 0;

static void mixer_task()
{
    while (mixing)
    {
        music_gain = musicVolume * 20;
        if (RD(PLAYER + 16) == 2) ring_service(RD(PLAYER + 68) - the_ring);
        msleep(10);
    }
    mixer_done = 1;
}

static void clear_slot()
{
    volatile uint32_t *slot = (volatile uint32_t *)SLOT_TABLE;
    *(volatile uint8_t *)SLOT_CHARS = 0;
    msleep(50);
    for (int i = 0; i < 6; i++) slot[i] = 0;
}

void doom_music_task()
{
    static struct canon_music info;
    static char path[] = "L:/LIVE.WAV";
    static char mark[4] = "1";
    volatile uint32_t *slot = (volatile uint32_t *)SLOT_TABLE;
    volatile uint8_t *letter = (volatile uint8_t *)SLOT_CHARS;
    uint32_t size = 0;

    while (!doom_running) msleep(200);
    if (!right_firmware()) return;
    if (_FIO_GetFileSize(TRY_FILE, &size) == 0) { mus_note("skipped: MUSIC.TRY is there, last start may have failed"); return; }
    wait_ms(3000);
    if (music_stop) return;
    if (!MUSIC_STRUCT || !audio_ready()) { mus_note("skipped: audio not ready"); return; }
    if (APROC_CNT != 0 || mus_status() != 0) { mus_note("skipped: the camera is using audio (video mode?)"); return; }
    for (int i = 0; i < 6; i++) if (slot[i]) { mus_note("skipped: slot in use"); return; }
    if (letter[0] || letter[1]) { mus_note("skipped: slot letter in use"); return; }

    sync_caches();
    dump_file("MUSIC.TRY", (uint32_t)mark, 1);
    if (_FIO_GetFileSize(TRY_FILE, &size) != 0) { mus_note("skipped: could not write MUSIC.TRY"); return; }

    music_busy = 1;
    // without memory for music there are still effects
    uint8_t *mem = _AllocateMemory(MUSIC_FRAMES * 2 + IO_BYTES + 64);
    uint32_t phys = (uint32_t)mem & ~0x40000000;
    if (mem && phys < DOOM_HI && phys + MUSIC_FRAMES * 2 + IO_BYTES + 64 > DOOM_LO) mem = 0; // never Doom's memory
    if (mem)
    {
        uint32_t a = ((uint32_t)mem + 63) & ~63u;
        memset((void *)a, 0, IO_BYTES + MUSIC_FRAMES * 2);
        sync_caches();
        io_buf = (uint8_t *)(a | 0x40000000);
        music_buf = (int16_t *)(a + IO_BYTES);
    }

    slot[0] = (uint32_t)&live_open;
    slot[1] = (uint32_t)&live_close;
    slot[2] = (uint32_t)&live_read;
    slot[3] = (uint32_t)&live_seek;
    slot[4] = (uint32_t)&live_none;
    slot[5] = (uint32_t)&live_none;
    letter[0] = 'L';
    info.path = path;
    info.callback = 0xE0280231; // MusicPlay's own end-of-song callback
    info.size = 0x17700;
    info.volume = 3;
    ((int (*)(void *, int))(A_PREPARE | 1))(&info, 1);
    the_ring = RD(MUSIC_STRUCT + 12);
    size = RD(MUSIC_STRUCT + 8);
    const char *why = 0;
    if (!ram_ok(the_ring) || size != RING_SIZE) why = "stopped: unexpected ring";
    else if (!buffers_safe()) why = "stopped: audio buffer overlaps Doom";
    if (!why)
    {
        sync_caches(); // Canon has just cleared the ring; push that out before writing around the cache
        ((int (*)(void *))(A_PLAY | 1))(&info);
        for (int t = 0; t < 2000 && RD(PLAYER + 16) != 2 && !music_stop; t += 10) msleep(10);
        if (RD(PLAYER + 16) != 2 || RD(PLAYER + 60) != the_ring || RD(PLAYER + 64) != size) why = "stopped: player did not start";
        else if (!buffers_safe()) why = "stopped: audio buffer overlaps Doom";
    }
    if (!why && !music_stop)
    {
        if (APROC_CNT != 0 && audio_ready()) ((void (*)(int))(A_VOLUME | 1))(CANON_VOLUME);
        ring_start((void *)(the_ring | 0x40000000), size); // uncached: the audio hardware reads memory directly
        mixer_done = 0;
        mixing = 1;
        audio_on = 1;
        task_create("DOOMMIX", 0x1a, 0x1000, mixer_task, 0);
        if (music_buf)
        {
            reader_done = 0;
            task_create("DOOMRD", 0x1d, 0x1000, music_reader_task, 0);
        }
        for (int t = 0; !music_stop; t += 50)
        {
            msleep(50);
            if (RD(PLAYER + 16) != 2) { why = "stopped: player stopped by itself"; break; }
            if (t == 5000) _FIO_RemoveFile(TRY_FILE); // started fine
        }
        audio_on = 0;
        for (int c = 0; c < MIX_CHANNELS; c++) mix_stop(c);
        mixing = 0;
        for (int t = 0; t < 1000 && !mixer_done; t += 10) msleep(10);
    }
    call("MusicStop");
    msleep(300);
    call("MusicEnd");
    for (int t = 0; t < 2000 && (APROC_CNT != 0 || live_opens > live_closes); t += 50) msleep(50);
    clear_slot();
    _FIO_RemoveFile(TRY_FILE); // got here, so nothing froze
    for (int t = 0; t < 1000 && !reader_done; t += 50) msleep(50);
    static char line[160];
    M_snprintf(line, sizeof(line), "%s late=%d music_gaps_ms=%d music_memory=%d", why ? why : "ended normally",
               (int)ring_late, (int)(music_gaps / 48), music_buf != 0);
    mus_note(line);
    music_busy = 0; // last: the restart on quit waits for this
}

// ---------------------------------------------------------------- Doom's side

static int ch_lump[MIX_CHANNELS];  // lump held in memory for this channel, -1 none
static int ch_ended[MIX_CHANNELS]; // when it was first seen silent, -1 while playing

// lets the lump go once the mixer can't still be reading it
static void let_go(int c)
{
    int lump = ch_lump[c];
    ch_lump[c] = -1;
    for (int i = 0; i < MIX_CHANNELS; i++) if (ch_lump[i] == lump) return; // another channel has it
    W_ReleaseLumpNum(lump);
}

static void sfx_update(void)
{
    int now = I_GetTimeMS();
    for (int c = 0; c < MIX_CHANNELS; c++)
    {
        if (ch_lump[c] < 0) continue;
        if (mix_playing(c)) ch_ended[c] = -1;
        else if (ch_ended[c] < 0) ch_ended[c] = now;
        else if (now - ch_ended[c] > 100) let_go(c);
    }
}

static boolean sfx_init(boolean use_sfx_prefix)
{
    for (int c = 0; c < MIX_CHANNELS; c++) { ch_lump[c] = -1; ch_ended[c] = -1; }
    return true;
}

static void sfx_shutdown(void)
{
    for (int c = 0; c < MIX_CHANNELS; c++) mix_stop(c);
}

// -1 (no such sound) is remembered by Doom and checked in sfx_start
static int sfx_lump(sfxinfo_t *sfx)
{
    char name[9];
    if (sfx->link) sfx = sfx->link;
    M_snprintf(name, sizeof(name), "ds%s", DEH_String(sfx->name));
    return W_CheckNumForName(name);
}

static int sfx_start(sfxinfo_t *sfx, int c, int vol, int sep)
{
    if (!audio_on || c < 0 || c >= MIX_CHANNELS || sfx->lumpnum < 0) return -1;
    mix_stop(c);
    if (ch_lump[c] >= 0 && ch_lump[c] != sfx->lumpnum)
    {
        let_go(c); // the memory stays readable, so at worst the mixer ends its 10 ms block with noise
    }
    uint32_t len = W_LumpLength(sfx->lumpnum);
    const uint8_t *data = W_CacheLumpNum(sfx->lumpnum, PU_STATIC);
    ch_lump[c] = sfx->lumpnum;
    ch_ended[c] = -1;
    return mix_start(c, data, len, vol) ? c : -1;
}

static void sfx_params(int c, int vol, int sep) { mix_volume(c, vol); }
static void sfx_stop(int c) { mix_stop(c); }
static boolean sfx_playing(int c) { return mix_playing(c) != 0; }

static snddevice_t sfx_devices[] = {SNDDEVICE_SB};

sound_module_t sound_200d_module = {
    sfx_devices, 1, sfx_init, sfx_shutdown, sfx_lump, sfx_update, sfx_params, sfx_start, sfx_stop, sfx_playing, NULL};
