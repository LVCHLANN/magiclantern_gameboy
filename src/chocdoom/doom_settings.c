// Remembers Doom's settings in DOOM/SETTINGS.CFG on the card.
// (The original config code in m_config.c is compiled out in this port.)
//
// One "name value" per line. Unknown names, bad numbers and values out of range are ignored,
// so a damaged file can only mean default settings.

#ifndef SETTINGS_TEST
#include "dryos.h"
#include "fio-ml.h"
extern int I_GetTimeMS(void);
extern uint32_t FIO_GetFileSize_direct(const char *filename);
#endif

extern int musicVolume;  // s_sound.c
extern int sfxVolume;    // s_sound.c
extern int run_toggle;   // g_game.c
extern int showMessages; // m_menu.c
extern int screenblocks; // m_menu.c
extern int detailLevel;  // m_menu.c

#define SETTINGS_FILE "DOOM/SETTINGS.CFG"
#define SETTINGS_MAX 512 // bytes

static const struct { const char *name; int *value; int min, max; } settings[] = {
    {"music_volume", &musicVolume, 0, 15},
    {"sfx_volume", &sfxVolume, 0, 15},
    {"run", &run_toggle, 0, 1},
    {"messages", &showMessages, 0, 1},
    {"screen_size", &screenblocks, 3, 11},
    {"low_detail", &detailLevel, 0, 1},
};
#define SETTINGS_COUNT ((int)(sizeof(settings) / sizeof(settings[0])))

static int saved[SETTINGS_COUNT]; // what the card has (or the defaults, if it has nothing)
static int loaded = 0;

// reads "name value" lines; len bytes, no terminator needed
static void parse_settings(const char *s, int len)
{
    int i = 0;
    while (i < len)
    {
        int start = i;
        while (i < len && s[i] != '\n' && s[i] != '\r') i++;
        int end = i;
        while (i < len && (s[i] == '\n' || s[i] == '\r')) i++;
        for (int k = 0; k < SETTINGS_COUNT; k++)
        {
            const char *n = settings[k].name;
            int p = start;
            while (p < end && *n && s[p] == *n) { p++; n++; }
            if (*n || p >= end || s[p] != ' ') continue;
            p++;
            int v = 0, digits = 0;
            while (p < end && s[p] >= '0' && s[p] <= '9' && digits < 4) { v = v * 10 + s[p] - '0'; p++; digits++; }
            if (digits && p == end && v >= settings[k].min && v <= settings[k].max) *settings[k].value = v;
        }
    }
}

static int put(char *buf, int n, const char *t)
{
    while (*t) buf[n++] = *t++;
    return n;
}

// always fits: 6 short lines in SETTINGS_MAX
static int format_settings(char *buf)
{
    int n = 0;
    for (int k = 0; k < SETTINGS_COUNT; k++)
    {
        int v = *settings[k].value;
        if (v < settings[k].min) v = settings[k].min;
        if (v > settings[k].max) v = settings[k].max;
        n = put(buf, n, settings[k].name);
        buf[n++] = ' ';
        if (v >= 10) buf[n++] = '0' + v / 10;
        buf[n++] = '0' + v % 10;
        buf[n++] = '\n';
    }
    return n;
}

static int differs(const int *from)
{
    for (int k = 0; k < SETTINGS_COUNT; k++) if (*settings[k].value != from[k]) return 1;
    return 0;
}

static void remember(int *to)
{
    for (int k = 0; k < SETTINGS_COUNT; k++) to[k] = *settings[k].value;
}

#ifndef SETTINGS_TEST
// once, before the menus and the view are set up
void doom_settings_load(void)
{
    static char buf[SETTINGS_MAX];
    uint32_t size = FIO_GetFileSize_direct(SETTINGS_FILE);
    if (size > 0 && size <= SETTINGS_MAX)
    {
        FILE *f = FIO_OpenFile(SETTINGS_FILE, O_RDONLY | O_SYNC);
        if (f)
        {
            int got = FIO_ReadFile(f, buf, size);
            FIO_CloseFile(f);
            if (got > 0 && got <= (int)size) parse_settings(buf, got);
        }
    }
    remember(saved);
    loaded = 1;
}

static void save_now(void)
{
    static char buf[SETTINGS_MAX];
    remember(saved); // even if writing fails, so a full card isn't tried again every frame
    int n = format_settings(buf);
    FILE *f = FIO_CreateFile(SETTINGS_FILE);
    if (!f) return;
    FIO_WriteFile(f, buf, n);
    FIO_CloseFile(f);
}

// every frame: saves once nothing has changed for 3 seconds
void doom_settings_tick(void)
{
    static int last[SETTINGS_COUNT];
    static int since = 0, started = 0;
    if (!loaded) return;
    int now = I_GetTimeMS();
    if (!started || differs(last)) { remember(last); since = now; started = 1; }
    if (differs(saved) && now - since >= 3000) save_now();
}

// on quit
void doom_settings_quit(void)
{
    if (loaded && differs(saved)) save_now();
}
#endif
