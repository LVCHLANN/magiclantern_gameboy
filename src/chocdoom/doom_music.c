// Background music for the Canon 200D, firmware 1.0.1 only.
//
// Uses Canon's own player ("MusicPlay" plays DCIM/MUSIC/MUSIC_01.WAV, then MUSIC_03.WAV,
// alternately) while Doom runs. Put the same 48 kHz 16-bit stereo WAV in both. No WAV, no music.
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
        {A_VOLUME, 0x4604B538}, {A_STATUS, 0x200349CA}, {0xE028057C, 0x488EB570},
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

void doom_music_task()
{
    uint32_t size = 0;
    while (!doom_running) msleep(200);
    if (!right_firmware()) return;
    if (_FIO_GetFileSize("B:/DCIM/MUSIC/MUSIC_01.WAV", &size) != 0 || size <= 44) return;
    if (_FIO_GetFileSize("B:/DCIM/MUSIC/MUSIC_03.WAV", &size) != 0 || size <= 44) return;
    if (_FIO_GetFileSize(TRY_FILE, &size) == 0) { mus_note("skipped: MUSIC.TRY is there, last start may have failed"); return; }

    wait_ms(3000);
    if (music_stop) return;
    if (!MUSIC_STRUCT || !audio_ready()) { mus_note("skipped: audio not ready"); return; }
    if (APROC_CNT != 0 || mus_status() != 0) { mus_note("skipped: camera is using audio (video mode?)"); return; }

    static char mark[4] = "1";
    sync_caches();
    dump_file("MUSIC.TRY", (uint32_t)mark, 1);
    if (_FIO_GetFileSize(TRY_FILE, &size) != 0) { mus_note("skipped: could not write MUSIC.TRY"); return; }

    music_busy = 1;
    int first = 1, ok = 1;
    while (ok && !music_stop)
    {
        if (APROC_CNT != 0) { mus_note("stopped: something else started using audio"); break; }
        call("MusicPlay");
        // the player's own task picks the request up a moment later
        for (int t = 0; t < 2000 && mus_status() != 1 && !music_stop; t += 50) msleep(50);
        int vol = musicVolume;
        set_volume(vol);
        if (!buffers_safe()) { mus_note("stopped: audio buffer overlaps Doom"); ok = 0; }
        else if (mus_status() != 1 && !music_stop) { mus_note("stopped: player did not start"); ok = 0; }
        for (int t = 0; ok && !music_stop && mus_status() == 1; t += 50)
        {
            msleep(50);
            if (musicVolume != vol) { vol = musicVolume; set_volume(vol); }
            if (first && t >= 5000) { first = 0; _FIO_RemoveFile(TRY_FILE); } // started fine
        }
        call("MusicStop");
        msleep(300);
        call("MusicEnd");
        msleep(100);
    }
    _FIO_RemoveFile(TRY_FILE); // got here, so nothing froze
    music_busy = 0;
}
