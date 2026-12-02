// Game Boy for the Canon EOS 200D: game list, emulation loop, picture, buttons and saves.
// Peanut-GB (peanut_gb.h, MIT licence) does the emulation. No camera code in here: see gb_plat.h.
//
// Games: .GB files in the GB folder on the card. Saves go next to them as .SAV.
// Original Game Boy only. Colour-only games are refused; games that also run on the
// original Game Boy work, in four shades.
#pragma GCC optimize("O2")

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "gb_plat.h"
#include "font8x8.h"

#define ENABLE_SOUND 0
#define PEANUT_GB_HIGH_LCD_ACCURACY 1
#include "peanut_gb.h"

#define GB_DIR "B:/GB"
#define ROM_MAX (4 * 1024 * 1024)
#define FRAME_US 16742 // 70224 cycles at 4194304 Hz

// where the game goes on the 960x540 screen: 3 times the size, in the middle of what the LCD shows
#define SCALE 3
#define GX (120 + (720 - 160 * SCALE) / 2)
#define GY (30 + (480 - 144 * SCALE) / 2)

static struct gb_s gb;
static const uint8_t *rom;
static uint32_t rom_size;
static uint8_t cart_ram[0x20000];
static uint32_t cart_ram_size;
static int ram_dirty;
static uint32_t ram_changed_at;
static volatile int emu_error;
static uint16_t emu_error_addr;

// Peanut-GB's error callback must not return: it jumps back out of gb_run_frame instead
#ifdef GB_HOST_TEST
#include <setjmp.h>
static jmp_buf emu_jmp;
#define EMU_TRY() (setjmp(emu_jmp) == 0)
#define EMU_THROW() longjmp(emu_jmp, 1)
#else
static void *emu_jmp[5];
#define EMU_TRY() (__builtin_setjmp(emu_jmp) == 0)
#define EMU_THROW() __builtin_longjmp(emu_jmp, 1)
#endif

static uint8_t frame[144][160]; // what Peanut-GB drew: shade in bits 0-1, layer in bits 4-5
static int frame_done;

static char note[160];
#define NOTE(...) do { snprintf(note, sizeof note, __VA_ARGS__); plat_note(note); } while (0)

// ---------------------------------------------------------------- Peanut-GB callbacks

static uint8_t rom_read(struct gb_s *g, const uint_fast32_t a)
{
    (void)g;
    return a < rom_size ? rom[a] : 0xFF;
}

static uint8_t ram_read(struct gb_s *g, const uint_fast32_t a)
{
    (void)g;
    return a < sizeof cart_ram ? cart_ram[a] : 0xFF;
}

static void ram_write(struct gb_s *g, const uint_fast32_t a, const uint8_t v)
{
    (void)g;
    if (a < sizeof cart_ram && cart_ram[a] != v)
    {
        cart_ram[a] = v;
        ram_dirty = 1;
        ram_changed_at = plat_us();
    }
}

static void emu_err(struct gb_s *g, const enum gb_error_e e, const uint16_t addr)
{
    (void)g;
    if (!emu_error) { emu_error = (int)e + 1; emu_error_addr = addr; }
    EMU_THROW();
}

static void draw_line(struct gb_s *g, const uint8_t *px, const uint_fast8_t line)
{
    (void)g;
    if (line < 144)
    {
        memcpy(frame[line], px, 160);
        if (line == 143) frame_done = 1;
    }
}

// ---------------------------------------------------------------- drawing

static uint32_t *fb;

static void fill(int x0, int y0, int w, int h, uint32_t c)
{
    for (int y = y0; y < y0 + h; y++)
    {
        uint32_t *p = fb + 960 * y + x0;
        for (int x = 0; x < w; x++) p[x] = c;
    }
}

static void text(int x, int y, int s, uint32_t c, const char *t)
{
    for (; *t; t++, x += 8 * s)
    {
        int ch = (unsigned char)*t - 32;
        if (ch < 0 || ch >= 96) continue;
        for (int r = 0; r < 8; r++)
            for (int b = 0; b < 8; b++)
                if (font8x8[ch][r] >> b & 1) fill(x + b * s, y + r * s, s, s, c);
    }
}

static int text_w(const char *t, int s) { return (int)strlen(t) * 8 * s; }
static void text_c(int y, int s, uint32_t c, const char *t) { text(120 + (720 - text_w(t, s)) / 2, y, s, c, t); }

#define C_BACK  0xff181818
#define C_TEXT  0xffe8e8e8
#define C_DIM   0xff909090
#define C_HI    0xff3c6e46

// four shades from light to dark, a little green like the original screen
static const uint32_t shades[4] = {0xffd8e8c0, 0xff98b880, 0xff4a6850, 0xff142018};
static uint32_t lut[64];

static void make_lut(void)
{
    for (int i = 0; i < 64; i++) lut[i] = shades[i & 3]; // same shades for background and both sprite palettes
}

// the picture as it is on the screen now; lines that didn't change aren't drawn again
static uint8_t on_screen[144][160];
static int on_screen_ok;      // 0: draw every line next time
static uint32_t wait_us, lines_drawn;

// one screen row of the game, 160 * SCALE pixels, 8 at a time
static void put_row(uint32_t *d, const uint32_t *s)
{
    for (int i = 0; i < 160 * SCALE; i += 8)
    {
        uint32_t a = s[i], b = s[i + 1], c = s[i + 2], e = s[i + 3];
        uint32_t f = s[i + 4], g = s[i + 5], h = s[i + 6], k = s[i + 7];
        d[i] = a; d[i + 1] = b; d[i + 2] = c; d[i + 3] = e;
        d[i + 4] = f; d[i + 5] = g; d[i + 6] = h; d[i + 7] = k;
    }
}

static void show_frame(void)
{
    static uint32_t row[160 * SCALE];
    uint32_t w0 = plat_us();
    plat_show_wait(); // the last picture must be on the LCD before this one is drawn over it
    wait_us += plat_us() - w0;
    for (int y = 0; y < 144; y++)
    {
        const uint8_t *s = frame[y];
        if (on_screen_ok && memcmp(on_screen[y], s, 160) == 0) continue;
        memcpy(on_screen[y], s, 160);
        lines_drawn++;
        uint32_t *r = row;
        for (int x = 0; x < 160; x++)
        {
            uint32_t c = lut[s[x] & 0x33 & 63];
            r[0] = c; r[1] = c; r[2] = c;
            r += 3;
        }
        uint32_t *d = fb + 960 * (GY + SCALE * y) + GX;
        for (int k = 0; k < SCALE; k++) put_row(d + 960 * k, row);
    }
    on_screen_ok = 1;
    plat_show_start(); // the camera sends it to the LCD while the next frame is worked out
}

static void clear(void)
{
    fill(120, 30, 720, 480, C_BACK);
}

// ---------------------------------------------------------------- buttons

static int held_last;
static uint32_t taps_last[TAP_COUNT];

// buttons pressed since the last call
static int pressed(void)
{
    int h = plat_held(), p = h & ~held_last;
    held_last = h;
    return p;
}

static void message(const char *a, const char *b, const char *c)
{
    clear();
    text_c(170, 4, C_TEXT, a);
    if (b) text_c(270, 3, C_TEXT, b);
    if (c) text_c(320, 3, C_TEXT, c);
    text_c(450, 2, C_DIM, "DISP+TRASH: NORMAL CAMERA");
    plat_show();
}

// waits for SET or DISP; 0 if the user quit instead
static int wait_ok(void)
{
    pressed();
    while (!plat_quit())
    {
        if (pressed() & (BTN_SET | BTN_A)) return 1;
        plat_sleep_ms(20);
    }
    return 0;
}

// ---------------------------------------------------------------- one game

static int ends_with(const char *s, const char *e)
{
    int n = strlen(s), m = strlen(e);
    if (n < m) return 0;
    for (int i = 0; i < m; i++)
    {
        char a = s[n - m + i], b = e[i];
        if (a >= 'a' && a <= 'z') a -= 32;
        if (a != b) return 0;
    }
    return 1;
}

static void save_ram(const char *path)
{
    if (!cart_ram_size) return;
    if (plat_write(path, cart_ram, cart_ram_size) == 0) ram_dirty = 0;
    else NOTE("could not write %s", path);
}

static void play(const char *name)
{
    char path[64], sav[64];
    snprintf(path, sizeof path, "%s/%s", GB_DIR, name);
    snprintf(sav, sizeof sav, "%s", path);
    { char *dot = strrchr(sav, '.'); if (dot) strcpy(dot, ".SAV"); }

    int size = plat_size(path);
    if (size < 0x150) { message("CAN'T READ", name, 0); NOTE("%s: size %d", name, size); wait_ok(); return; }
    if (size > ROM_MAX) { message("TOO BIG", name, "4 MB AT MOST"); wait_ok(); return; }
    message("LOADING", name, 0);
    NOTE("%s: %d bytes, loading", name, size);
    uint8_t *dst = plat_rom_load();
    NOTE("loading into %x", (unsigned)(uintptr_t)dst);
    int got_rom = plat_read(path, dst, size);
    NOTE("read %d bytes", got_rom);
    if (got_rom != size) { message("CAN'T READ", name, 0); wait_ok(); return; }
    plat_rom_loaded(size);
    rom = plat_rom_run();
    rom_size = size;
    NOTE("running from %x, header type %x", (unsigned)(uintptr_t)rom, rom[0x147]);

    if (rom[0x143] == 0xC0) { message("COLOR ONLY", name, "NEEDS A GAME BOY COLOR"); wait_ok(); return; }

    memset(cart_ram, 0xFF, sizeof cart_ram);
    ram_dirty = 0;
    emu_error = 0;
    enum gb_init_error_e e = gb_init(&gb, rom_read, ram_read, ram_write, emu_err, 0);
    if (e != GB_INIT_NO_ERROR)
    {
        const char *why = e == GB_INIT_CARTRIDGE_UNSUPPORTED ? "CARTRIDGE TYPE NOT SUPPORTED" : "DAMAGED FILE (BAD CHECKSUM)";
        NOTE("%s: init error %d, cartridge type %x", name, (int)e, rom[0x147]);
        message("CAN'T PLAY", name, why);
        wait_ok();
        return;
    }
    NOTE("emulator started");
    size_t rs = 0;
    cart_ram_size = gb_get_save_size_s(&gb, &rs) == 0 && rs <= sizeof cart_ram ? (uint32_t)rs : 0;
    if (cart_ram_size)
    {
        int have = plat_size(sav);
        if (have > 0)
        {
            int got = plat_read(sav, cart_ram, have < (int)cart_ram_size ? have : (int)cart_ram_size);
            NOTE("%s: loaded %d bytes of save", name, got);
        }
    }
    gb_init_lcd(&gb, draw_line);
    {
        // the cartridge clock (MBC3) starts from the camera's clock; its day counter is the day of the year
        static const int before[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
        int y, mo, d;
        struct tm t;
        memset(&t, 0, sizeof t);
        plat_clock(&y, &mo, &d, &t.tm_hour, &t.tm_min, &t.tm_sec);
        NOTE("clock %d-%d-%d %d:%d", y, mo, d, t.tm_hour, t.tm_min);
        t.tm_yday = (mo >= 1 && mo <= 12 ? before[mo - 1] : 0) + d - 1 + (mo > 2 && y % 4 == 0);
        gb_set_rtc(&gb, &t);
    }

    clear();
    fill(GX - 6, GY - 6, 160 * SCALE + 12, 144 * SCALE + 12, 0xff303030);
    plat_show();
    on_screen_ok = 0; wait_us = lines_drawn = 0;

    int start_left = 0, select_left = 0;
    for (int i = 0; i < TAP_COUNT; i++) taps_last[i] = plat_taps(i);

    uint32_t next = plat_us() + FRAME_US, began = plat_us();
    uint32_t frames = 0, shown = 0, late = 0, emu_us = 0, show_us = 0, window_work = 0, window_n = 0;

    while (!plat_quit() && !emu_error)
    {
        // buttons; Start and Select are taps, so hold them for 6 frames
        int h = plat_held();
        uint32_t t;
        if ((t = plat_taps(TAP_START)) != taps_last[TAP_START]) { taps_last[TAP_START] = t; start_left = 6; }
        if ((t = plat_taps(TAP_SELECT)) != taps_last[TAP_SELECT]) { taps_last[TAP_SELECT] = t; select_left = 6; }
        uint8_t j = 0;
        if (h & BTN_RIGHT) j |= JOYPAD_RIGHT;
        if (h & BTN_LEFT)  j |= JOYPAD_LEFT;
        if (h & BTN_UP)    j |= JOYPAD_UP;
        if (h & BTN_DOWN)  j |= JOYPAD_DOWN;
        if (h & BTN_A)     j |= JOYPAD_A;
        if (h & BTN_B)     j |= JOYPAD_B;
        if (start_left > 0)  { j |= JOYPAD_START; start_left--; }
        if (select_left > 0) { j |= JOYPAD_SELECT; select_left--; }
        gb.direct.joypad = (uint8_t)~j;

        uint32_t t0 = plat_us();
        frame_done = 0;
        if (EMU_TRY()) gb_run_frame(&gb);
        if (emu_error) break;
        if (frames == 0) NOTE("first frame done in %d us", (int)(plat_us() - t0));
        uint32_t t1 = plat_us();
        emu_us += t1 - t0;
        frames++;
        if (frame_done)
        {
            show_frame();
            shown++;
        }
        uint32_t t2 = plat_us();
        show_us += t2 - t1;

        // too slow for every frame: let Peanut-GB draw every other one (on average over 1 s)
        window_work += t2 - t0;
        if (++window_n == 60)
        {
            int avg = window_work / 60;
            if (!gb.direct.frame_skip && avg > FRAME_US - 1500) { gb.direct.frame_skip = 1; NOTE("frame skip on (%d us a frame)", avg); }
            else if (gb.direct.frame_skip && avg < FRAME_US / 2 - 1500) { gb.direct.frame_skip = 0; NOTE("frame skip off (%d us a frame)", avg); }
            window_work = window_n = 0;
        }

        if (ram_dirty && t2 - ram_changed_at > 3000000) save_ram(sav);

        // keep to the Game Boy's speed
        int32_t ahead = (int32_t)(next - plat_us());
        if (ahead < -100000) { next = plat_us(); late++; } // far behind: start again from now
        else while (ahead > 0)
        {
            if (ahead > 10000) plat_sleep_ms(10);
            ahead = (int32_t)(next - plat_us());
        }
        next += FRAME_US;
    }

    plat_show_wait();
    if (ram_dirty) save_ram(sav);
    uint32_t secs = (plat_us() - began) / 1000000;
    NOTE("%s: %d frames in %d s, %d shown, emulation %d us and drawing %d us a frame, %d times far behind",
         name, frames, secs, shown, frames ? emu_us / frames : 0, shown ? show_us / shown : 0, late);
    NOTE("drawing: %d us a frame waiting for the LCD, %d of 144 lines drawn a frame",
         shown ? wait_us / shown : 0, shown ? lines_drawn / shown : 0);
    if (emu_error)
    {
        static const char *const what[] = {"UNKNOWN ERROR", "UNKNOWN INSTRUCTION", "BAD READ", "BAD WRITE", "HALTED", "ERROR"};
        int w = emu_error - 1; if (w < 0 || w > 5) w = 5;
        char at[24];
        snprintf(at, sizeof at, "AT %x", emu_error_addr);
        NOTE("%s: stopped, %s at %x", name, what[w], emu_error_addr);
        message("GAME STOPPED", what[w], at);
        wait_ok();
    }
}

// ---------------------------------------------------------------- the list of games

#define MAX_GAMES 64
static char names[MAX_GAMES][32];

static int find_games(void)
{
    static char all[MAX_GAMES * 2][32];
    int n = plat_list(GB_DIR, all, MAX_GAMES * 2), k = 0;
    for (int i = 0; i < n && k < MAX_GAMES; i++)
        if (all[i][0] != '.' && (ends_with(all[i], ".GB") || ends_with(all[i], ".GBC"))) // not macOS's ._ files
            memcpy(names[k++], all[i], 32);
    // alphabetical
    for (int i = 1; i < k; i++)
        for (int j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; j--)
        {
            char t[32];
            memcpy(t, names[j], 32); memcpy(names[j], names[j - 1], 32); memcpy(names[j - 1], t, 32);
        }
    return k;
}

static void draw_list(int n, int sel)
{
    clear();
    text_c(50, 4, C_TEXT, "GAME BOY");
    const int rows = 10, top = sel < rows ? 0 : sel - rows + 1;
    for (int i = top; i < n && i < top + rows; i++)
    {
        int y = 120 + (i - top) * 30;
        if (i == sel) fill(150, y - 4, 660, 30, C_HI);
        char s[30];
        snprintf(s, sizeof s, "%s", names[i]);
        text(170, y, 3, C_TEXT, s);
    }
    text_c(430, 2, C_DIM, "SET: PLAY   UP/DOWN: CHOOSE");
    text_c(460, 2, C_DIM, "DISP+TRASH: NORMAL CAMERA");
    plat_show();
}

void gb_main(void)
{
    fb = plat_screen();
    make_lut();
    plat_mkdir(GB_DIR);
    int sel = 0;
    while (!plat_quit())
    {
        int n = find_games();
        if (n == 0)
        {
            message("NO GAMES FOUND", "PUT .GB FILES IN THE", "GB FOLDER ON THE CARD");
            while (!plat_quit()) plat_sleep_ms(100);
            break;
        }
        if (sel >= n) sel = n - 1;
        draw_list(n, sel);
        pressed();
        int go = 0;
        while (!plat_quit() && !go)
        {
            int p = pressed();
            if (p & BTN_UP)   { sel = (sel + n - 1) % n; draw_list(n, sel); }
            if (p & BTN_DOWN) { sel = (sel + 1) % n; draw_list(n, sel); }
            if (p & (BTN_SET | BTN_A)) go = 1;
            plat_sleep_ms(20);
        }
        if (go) play(names[sel]);
    }
    clear();
    plat_show();
}
