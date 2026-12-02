// Canon EOS 200D (firmware 1.0.1 only) side of the Game Boy: buttons, screen, card, quitting.
// Implements gb_plat.h for gb_front.c, and replaces Canon's GUI task like Doom's i_video.c does.
//
// Buttons: D-pad, DISP = A, touching the screen = B, INFO = Start, MENU = Select, SET = OK in the list.
// DISP + Trash: back to the normal camera (the camera restarts). In the normal camera,
// DISP + Trash restarts into the Game Boy.

#include <stdint.h>
#include "dryos.h"
#include "fio-ml.h"
#include "gui-common.h"
#include "consts.h"
#include "gb_plat.h"

extern void XimrExe(uint32_t);
extern void sync_caches();
extern void dump_file(char *name, uint32_t addr, uint32_t size);
extern FILE *_FIO_CreateFile(const char *name);
extern int _FIO_WriteFile(FILE *f, const void *buf, size_t size);
extern void GUI_Control(int bgmt_code, int obj, int arg, int unknown);
extern void _prop_request_change(unsigned property, const void *addr, size_t len);
extern void gui_init_end(void);
extern void gb_main(void);

extern int inited;               // minimal-d678.c: the game has started
extern volatile int skip_doom;   // minimal-d678.c: Trash during start-up, use the normal camera
extern volatile int doom_off;    // minimal-d678.c: the camera owns the screen and buttons

#define REBOOT_EVENT 0x7D00      // private fake event: restart the camera from the GUI task
#define PRESS_DISP   0x08
#define UNPRESS_DISP 0x09
#define TOUCH_DOWN   0x8D        // type 2
#define TOUCH_UP     0x8E

static volatile int held, quit_asked, running;
static volatile uint32_t taps[TAP_COUNT];

// ---------------------------------------------------------------- Canon's GUI task, replaced

struct gui_main_struct
{
    void *obj;
    uint32_t counter_550d;
    uint32_t off_0x08;
    uint32_t counter;
    uint32_t off_0x10, off_0x14, off_0x18, off_0x1c, off_0x20, off_0x24, off_0x28, off_0x2c;
    struct msg_queue *msg_queue;
    struct msg_queue *off_0x34;
    struct msg_queue *msg_queue_550d;
    uint32_t off_0x3c;
};
extern struct gui_main_struct gui_main_struct;

static const struct { int down, up, bit; } holds[] = {
    {BGMT_PRESS_RIGHT, BGMT_UNPRESS_RIGHT, BTN_RIGHT},
    {BGMT_PRESS_LEFT,  BGMT_UNPRESS_LEFT,  BTN_LEFT},
    {BGMT_PRESS_UP,    BGMT_UNPRESS_UP,    BTN_UP},
    {BGMT_PRESS_DOWN,  BGMT_UNPRESS_DOWN,  BTN_DOWN},
    {PRESS_DISP,       UNPRESS_DISP,       BTN_A},
    {BGMT_Q_SET,       BGMT_Q_SET_UNPRESS, BTN_SET},
};

void ml_gui_main_task()
{
    struct event *event = 0;
    void *funcs[GMT_NFUNCS];
    int disp_held = 0, disp_pressed_in_game = 0;
    static int restart_value = 0;
    memcpy(funcs, (void *)GMT_FUNCTABLE, 4 * GMT_NFUNCS);
    gui_init_end();

    while (1)
    {
        msg_queue_receive(gui_main_struct.msg_queue, &event, 0);
        gui_main_struct.counter--;
        if (!event) continue;
        int index = event->type;

        if (event->type == 0 && event->param == REBOOT_EVENT && IS_FAKE(event))
        {
            _prop_request_change(0x80010003, &restart_value, 4); // PROP_REBOOT
            continue;
        }
        if (!inited && !doom_off && event->type == 0 && event->param == BGMT_TRASH)
            skip_doom = 1;

        if ((inited || doom_off) && event->type == 0)
        {
            if (event->param == PRESS_DISP) { disp_held = 1; disp_pressed_in_game = !doom_off; }
            if (event->param == UNPRESS_DISP)
            {
                disp_held = 0;
                if (disp_pressed_in_game && doom_off) continue; // Canon never saw the press
            }
            if (event->param == BGMT_TRASH && disp_held)
            {
                if (doom_off) _prop_request_change(0x80010003, &restart_value, 4); // into the game
                else if (running) quit_asked = 1;
                continue;
            }
        }

        if (inited && !doom_off)
        {
            if (event->type == 1) continue; // GUI mode changes
            if (event->type == 2 && (event->param == TOUCH_DOWN || event->param == TOUCH_UP))
            {
                if (event->param == TOUCH_DOWN) held |= BTN_B; else held &= ~BTN_B;
                continue; // Canon would redraw its screen under ours
            }
            if (event->type == 0)
            {
                int p = event->param, used = 0;
                for (unsigned i = 0; i < sizeof holds / sizeof holds[0]; i++)
                {
                    if (p == holds[i].down) { held |= holds[i].bit; used = 1; }
                    if (p == holds[i].up)   { held &= ~holds[i].bit; used = 1; }
                }
                if (p == BGMT_INFO) { taps[TAP_START]++; used = 1; }
                if (p == BGMT_MENU) { taps[TAP_SELECT]++; used = 1; }
                if (used || p <= 0x30 || p >= 0x60) continue; // like Doom: only 0x31-0x5F reach Canon
            }
        }

        if (IS_FAKE(event)) event->arg = 0;
        if (event->type == 0 && event->param < 0) continue;
        if (index >= GMT_NFUNCS || index < 0) continue;
        void (*f)(struct event *) = funcs[index];
        f(event);
    }
}

// ---------------------------------------------------------------- gb_plat.h

struct marv { uint32_t sig; uint32_t *bitmap; uint8_t *opacity; uint32_t flags, w, h, pmem; };

uint32_t plat_us(void) { return MEM(TIMER); }
void plat_sleep_ms(int ms) { msleep(ms < 10 ? 10 : ms); }
uint32_t *plat_screen(void) { return ((struct marv *)MEM(0xfd80))->bitmap; }
// Sending the screen to the LCD (XimrExe) takes 4.7 ms and the emulator waits for it.
// Doing it from a helper task (with create_named_semaphore / take_semaphore / give_semaphore)
// froze the camera on 2026-12-02 right after the helper started, so it is done directly.
void plat_show_start(void) { XimrExe(0xA09A0); }
void plat_show_wait(void) {}
void plat_show(void) { plat_show_wait(); XimrExe(0xA09A0); }
int plat_held(void) { return held; }
uint32_t plat_taps(int which) { return which >= 0 && which < TAP_COUNT ? taps[which] : 0; }
int plat_quit(void) { return quit_asked; }

int plat_list(const char *dir, char (*names)[32], int max)
{
    static struct fio_file f;
    struct fio_dirent *d = FIO_FindFirstEx(dir, &f);
    if (IS_ERROR(d)) return 0;
    int n = 0;
    do
    {
        if (f.mode & 0x10) continue; // a folder
        if (n >= max) break;
        int i = 0;
        for (; i < 31 && f.name[i]; i++) names[n][i] = f.name[i];
        names[n][i] = 0;
        n++;
    } while (FIO_FindNextEx(d, &f) == 0);
    FIO_FindClose(d);
    return n;
}

int plat_size(const char *path)
{
    uint32_t size = 0;
    return FIO_GetFileSize(path, &size) == 0 ? (int)size : -1;
}

int plat_read(const char *path, void *dst, int max)
{
    FILE *f = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!f) return -1;
    // FIO_ReadFile copies cached destinations through a small buffer, 8 KB at a time at most
    int chunk = dst == CACHEABLE(dst) ? 8192 : 512 * 1024, got = 0;
    while (got < max)
    {
        int want = max - got < chunk ? max - got : chunk;
        int r = FIO_ReadFile(f, (uint8_t *)dst + got, want);
        if (r <= 0) break;
        got += r;
        if (r < want) break;
    }
    FIO_CloseFile(f);
    return got;
}

int plat_write(const char *path, const void *src, int len)
{
    FILE *f = FIO_CreateFile(path);
    if (!f) return -1;
    int r = FIO_WriteFile(f, src, len);
    FIO_CloseFile(f);
    return r == len ? 0 : -1;
}

void plat_mkdir(const char *path) { FIO_CreateDirectory(path); }

// The camera's clock (LoadCalendarFromRTC) is untested on the 200D and is a suspect for a hang at
// "LOADING", so for now the cartridge clock starts from a fixed date.
void plat_clock(int *year, int *month, int *day, int *hour, int *min, int *sec)
{
    *year = 2026; *month = 1; *day = 1; *hour = 12; *min = 0; *sec = 0;
}

// The game sits in Doom's unreserved 6 MB block (the camera never used it while Doom ran):
// loaded from the card through the uncached address, run through the cached one (5x faster to read).
#define ROM_UNCACHED 0x56500000u
#define ROM_CACHED   0x16500000u
#define ROM_AREA     (4 * 1024 * 1024)
static int rom_cached = 1;

// clean and throw away the cached copy of an area, so the next read comes from memory
static void cache_drop(uint32_t a, uint32_t n)
{
    for (uint32_t p = a & ~31u; p < a + n; p += 32)
        asm volatile("mcr p15, 0, %0, c7, c14, 1" : : "r"(p)); // DCCIMVAC
    asm volatile("dsb" ::: "memory");
}

uint8_t *plat_rom_load(void)
{
    plat_note("clearing the cache");
    cache_drop(ROM_CACHED, ROM_AREA);
    plat_note("cache cleared"); // nothing old may be written back over the new game
    return (uint8_t *)ROM_UNCACHED;
}

void plat_rom_loaded(int size)
{
    cache_drop(ROM_CACHED, ROM_AREA);
    plat_note("cache cleared again, comparing");
    // both views must agree, or the game runs from the slow one
    const uint32_t *u = (const uint32_t *)ROM_UNCACHED, *c = (const uint32_t *)ROM_CACHED;
    rom_cached = 1;
    for (int i = 0; i < size / 4; i++)
        if (u[i] != c[i]) { rom_cached = 0; plat_note("cached view of the game differs: running uncached"); break; }
}

const uint8_t *plat_rom_run(void) { return (const uint8_t *)(rom_cached ? ROM_CACHED : ROM_UNCACHED); }

static char log_buf[4096];
static int log_len;

void plat_note(const char *line)
{
    int n = strlen(line);
    if (log_len + n + 2 > (int)sizeof log_buf) return;
    memcpy(log_buf + log_len, line, n);
    log_len += n;
    log_buf[log_len++] = '\n';
    sync_caches();
    dump_file("GBLOG.TXT", (uint32_t)log_buf, log_len);
}

// ---------------------------------------------------------------- start and quit

static void clear_screen(void)
{
    plat_show_wait();
    uint32_t *b = plat_screen();
    for (int y = 30; y < 30 + 480; y++)
        for (int x = 120; x < 120 + 720; x++)
            b[960 * y + x] = 0; // transparent: Canon's screen shows through
    XimrExe(0xA09A0);
}

// called by minimal-d678.c's start-up task; never returns
void gb_start(void)
{
    plat_note("Game Boy for the Canon 200D, Peanut-GB");
    running = 1;
    gb_main();
    running = 0;

    // back to the normal camera: restart it, with NODOOM.FLG telling the next start to skip the game once
    clear_screen();
    doom_off = 1;
    static char flag[4] = "1";
    FILE *f = _FIO_CreateFile("B:/NODOOM.FLG");
    if (f != (FILE *)-1 && f != 0)
    {
        sync_caches();
        _FIO_WriteFile(f, flag, 1);
        FIO_CloseFile(f);
    }
    GUI_Control(REBOOT_EVENT, 0, -123456, 0);
    while (1) msleep(1000);
}
