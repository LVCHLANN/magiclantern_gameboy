// Runs the camera's Game Boy front end (src/gb/gb_front.c) on a computer, with a pretend camera:
// a virtual clock, scripted buttons, a folder standing in for the card, and screenshots as .ppm files.
//
//   cc -O2 -DGB_HOST_TEST -I ../../src/gb gb_mac.c -o gb_mac
//   ./gb_mac CARD_FOLDER OUT_FOLDER
// CARD_FOLDER/GB holds the games. The script below presses buttons and takes screenshots.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include "gb_plat.h"
#include "../../src/gb/gb_front.c"

static const char *card, *outdir;
static uint32_t screen_buf[960 * 540];
static uint64_t now_us;
static int shots;

// the script, in milliseconds since start
struct step { int from, to, held, start_tap, select_tap; const char *shot; };
static const struct step script[] = {
    {   300,   300, 0, 0, 0, "1_list" },
    {   400,   450, BTN_DOWN, 0, 0, 0 },     // move down and back up again
    {   500,   500, 0, 0, 0, "1b_list_moved" },
    {   550,   600, BTN_UP, 0, 0, 0 },
    {   700,   800, BTN_SET, 0, 0, 0 },      // play the first game
    {  2000,  2000, 0, 0, 0, "2_nothing_held" },
    {  2500,  3500, BTN_RIGHT | BTN_A, 0, 0, 0 },
    {  3000,  3000, 0, 0, 0, "3_right_and_A" },
    {  4000,  5000, BTN_LEFT | BTN_UP | BTN_B, 0, 0, 0 },
    {  4500,  4500, 0, 0, 0, "4_left_up_B" },
    {  5500,  5500, 0, 1, 0, 0 },           // INFO tap = Start for 6 frames
    {  5520,  5520, 0, 0, 0, "5_start_tap" },
    {  6000,  6100, BTN_A, 0, 0, 0 },       // two more A presses
    {  6300,  6400, BTN_A, 0, 0, 0 },
    {  7000,  7000, 0, 0, 0, "6_after_A_presses" },
};
#define END_MS 8000

static int ms(void) { return (int)(now_us / 1000); }

uint32_t plat_us(void) { now_us += 50; return (uint32_t)now_us; }
void plat_sleep_ms(int m) { now_us += (uint64_t)m * 1000; }
uint32_t *plat_screen(void) { return screen_buf; }

static void write_ppm(const char *name)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s.ppm", outdir, name);
    FILE *f = fopen(p, "wb");
    fprintf(f, "P6 720 480 255\n");
    for (int y = 30; y < 510; y++)
        for (int x = 120; x < 840; x++)
        {
            uint32_t c = screen_buf[960 * y + x];
            fputc(c >> 16 & 255, f); fputc(c >> 8 & 255, f); fputc(c & 255, f);
        }
    fclose(f);
    shots++;
}

static int done_shot[64];
void plat_show(void)
{
    for (unsigned i = 0; i < sizeof script / sizeof script[0]; i++)
        if (script[i].shot && !done_shot[i] && ms() >= script[i].from) { done_shot[i] = 1; write_ppm(script[i].shot); }
}

void plat_show_start(void) { plat_show(); }
void plat_show_wait(void) {}

int plat_held(void)
{
    int h = 0;
    for (unsigned i = 0; i < sizeof script / sizeof script[0]; i++)
        if (ms() >= script[i].from && ms() <= script[i].to) h |= script[i].held;
    return h;
}

uint32_t plat_taps(int which)
{
    uint32_t n = 0;
    for (unsigned i = 0; i < sizeof script / sizeof script[0]; i++)
        if (ms() >= script[i].from && (which == TAP_START ? script[i].start_tap : script[i].select_tap)) n++;
    return n;
}

int plat_quit(void) { return ms() >= END_MS; }

// "B:/GB/X" -> CARD/GB/X
static void real(const char *path, char *out, int n) { snprintf(out, n, "%s/%s", card, path + 3); }

int plat_list(const char *dir, char (*names)[32], int max)
{
    char p[512]; real(dir, p, sizeof p);
    DIR *d = opendir(p);
    if (!d) return 0;
    int k = 0;
    struct dirent *e;
    while ((e = readdir(d)) && k < max)
        if (e->d_name[0] != '.') { snprintf(names[k], 32, "%s", e->d_name); k++; }
    closedir(d);
    return k;
}

int plat_size(const char *path)
{
    char p[512]; real(path, p, sizeof p);
    struct stat s;
    return stat(p, &s) == 0 ? (int)s.st_size : -1;
}

int plat_read(const char *path, void *dst, int max)
{
    char p[512]; real(path, p, sizeof p);
    FILE *f = fopen(p, "rb");
    if (!f) return -1;
    int n = (int)fread(dst, 1, max, f);
    fclose(f);
    return n;
}

int plat_write(const char *path, const void *src, int len)
{
    char p[512]; real(path, p, sizeof p);
    FILE *f = fopen(p, "wb");
    if (!f) return -1;
    int n = (int)fwrite(src, 1, len, f);
    fclose(f);
    printf("wrote %s (%d bytes) at %d ms\n", path, len, ms());
    return n == len ? 0 : -1;
}

void plat_mkdir(const char *path) { char p[512]; real(path, p, sizeof p); mkdir(p, 0755); }
void plat_clock(int *y, int *mo, int *d, int *h, int *mi, int *s) { *y = 2026; *mo = 12; *d = 2; *h = 12; *mi = 0; *s = 0; }

static uint8_t rom_mem[4 * 1024 * 1024];
uint8_t *plat_rom_load(void) { return rom_mem; }
const uint8_t *plat_rom_run(void) { return rom_mem; }
void plat_rom_loaded(int size) { (void)size; }
void plat_note(const char *line) { printf("note: %s\n", line); }

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: gb_mac CARD_FOLDER OUT_FOLDER\n"); return 1; }
    card = argv[1]; outdir = argv[2];
    gb_main();
    printf("%d screenshots, ended at %d ms\n", shots, ms());
    return 0;
}
