// Background music for the Canon 200D, firmware 1.0.1 only.
//
// Uses Canon's own WAV player while Doom runs. Each song is DOOM/MUSIC/D_<name>.WAV on the
// card (contrib/doom_music makes them). If a song's file is missing, DCIM/MUSIC/MUSIC_01.WAV
// is used instead, if it exists. Format: 48 kHz, 16-bit, stereo.
//
// Skipped when the camera is already using audio (video mode). MUSIC.TRY on the card marks a
// start in progress: if the camera froze while starting music, the next boot sees it and stays
// silent. Delete MUSIC.TRY to try again.

#include <stdint.h>
#include "dryos.h"

extern int call(const char *name, ...);
extern int _FIO_GetFileSize(const char *filename, uint32_t *size);
extern int _FIO_RemoveFile(const char *filename);
extern void dump_file(char *name, uint32_t addr, uint32_t size);
extern void sync_caches();

extern volatile int doom_running; // i_video.c
extern int musicVolume;           // s_sound.c, 0..15, set from Doom's Sound Volume menu

volatile int music_stop = 0; // set by D_DoomLoop on quit
volatile int music_busy = 0; // 1 while Canon's player belongs to us

#define TRY_FILE "B:/MUSIC.TRY"
#define RD(a) (*(volatile uint32_t *)(a))
#define A_VOLUME 0xE0546DE2 // SetAudioVolumeOut(0..10)
#define A_PREPARE 0xE02800B0 // (info, 1): opens the sound device, sets up buffers
#define A_PLAY 0xE027FC00    // (info): starts playing info's file
#define A_STATUS 0xE032203E // AprocMusicGetStatus, only reads memory: 0 idle, 1 playing
#define APROC_CNT RD(0xF98C + 24)  // audio processor "in use" counter
#define APROC_AREA RD(0xF98C + 36) // 5 (address, size) pairs, filled in once playback starts
#define AUDIO_IC RD(0x525C + 8)    // audio chip state
#define MUSIC_STRUCT RD(0x7814 + 16)
#define DOOM_LO 0x16500000 // Doom's 6 MB at 0x56500000, as a physical address
#define DOOM_HI 0x16B00000

static int mus_status() { return ((int (*)(void))(A_STATUS | 1))(); }

// why there is no music, for MUSLOG.TXT
static void mus_note(const char *why)
{
    static char buf[128];
    int n = 0;
    while (why[n] && n < (int)sizeof(buf) - 1) { buf[n] = why[n]; n++; }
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

static void set_volume(int doom_vol)
{
    int v = (doom_vol * 7 + 4) / 8; // Doom's default of 8 becomes 7 of Canon's 10
    if (v < 0) v = 0;
    if (v > 10) v = 10;
    if (APROC_CNT != 0 && audio_ready()) ((void (*)(int))(A_VOLUME | 1))(v);
}

// What Doom wants to hear. Written by the game, read by the music task.
static char want_name[12];
static volatile int want_loop = 0;
static volatile int want_seq = 0; // goes up with every change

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
    static const char dir[] = "B:/DOOM/MUSIC/D_";
    uint32_t size = 0;
    int n = 0;
    for (int i = 0; dir[i]; i++) song_path[n++] = dir[i];
    for (int i = 0; want_name[i]; i++) song_path[n++] = want_name[i];
    for (const char *e = ".WAV"; *e; e++) song_path[n++] = *e;
    song_path[n] = 0;
    if (_FIO_GetFileSize(song_path, &size) == 0 && size > 44) return 1;
    n = 0;
    for (const char *f = "B:/DCIM/MUSIC/MUSIC_01.WAV"; *f; f++) song_path[n++] = *f;
    song_path[n] = 0;
    return _FIO_GetFileSize(song_path, &size) == 0 && size > 44;
}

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

static void start_song()
{
    static struct canon_music info;
    info.repeat = 0;
    info.path = song_path;
    info.unknown = 0;
    info.gap = 0;
    info.callback = 0xE0280231; // MusicPlay's own end-of-song callback
    info.size = 0x17700;
    info.buffer = 0;
    info.output = 0;
    info.volume = 3; // set_volume follows straight after
    info.user = 0;
    ((int (*)(void *, int))(A_PREPARE | 1))(&info, 1);
    ((int (*)(void *))(A_PLAY | 1))(&info);
}

static void stop_song()
{
    call("MusicStop");
    msleep(300);
    call("MusicEnd");
    for (int t = 0; t < 2000 && APROC_CNT != 0; t += 50) msleep(50);
}

static int first_start = 1; // MUSIC.TRY is needed until music has played once

// marks the first start on the card; 0 if that failed
static int mark_start()
{
    static char mark[4] = "1";
    uint32_t size = 0;
    if (!first_start) return 1;
    sync_caches();
    dump_file("MUSIC.TRY", (uint32_t)mark, 1);
    return _FIO_GetFileSize(TRY_FILE, &size) == 0;
}

void doom_music_task()
{
    uint32_t size = 0;
    while (!doom_running) msleep(200);
    if (!right_firmware()) return;
    if (_FIO_GetFileSize(TRY_FILE, &size) == 0) { mus_note("skipped: MUSIC.TRY is there, last start may have failed"); return; }
    wait_ms(3000);
    if (music_stop) return;
    if (!MUSIC_STRUCT || !audio_ready()) { mus_note("skipped: audio not ready"); return; }

    int done_seq = 0; // the request that needs nothing more: finished, missing or failed
    while (!music_stop)
    {
        int seq = want_seq;
        if (seq == done_seq) { msleep(50); continue; }
        if (!find_song()) { done_seq = seq; continue; }
        if (seq != want_seq) continue; // changed while looking
        if (APROC_CNT != 0 || mus_status() != 0) { mus_note("stopped: the camera is using audio (video mode?)"); break; }
        if (!mark_start()) { mus_note("stopped: could not write MUSIC.TRY"); break; }

        music_busy = 1;
        start_song();
        // the player's own task picks the request up a moment later
        for (int t = 0; t < 2000 && mus_status() != 1 && !music_stop; t += 50) msleep(50);
        int vol = musicVolume;
        set_volume(vol);
        int safe = buffers_safe();
        int played = mus_status() == 1;
        for (int t = 0; safe && !music_stop && seq == want_seq && mus_status() == 1; t += 50)
        {
            msleep(50);
            if (musicVolume != vol) { vol = musicVolume; set_volume(vol); }
            if (first_start && t >= 5000) { first_start = 0; _FIO_RemoveFile(TRY_FILE); } // started fine
        }
        stop_song();
        if (first_start) _FIO_RemoveFile(TRY_FILE); // got here, so nothing froze
        music_busy = 0;
        if (!safe) { mus_note("stopped: audio buffer overlaps Doom"); break; }
        if (!played && !music_stop) { mus_note("could not play this file:"); mus_note(song_path); }
        if (!played || !want_loop) if (seq == want_seq) done_seq = seq;
    }
}
