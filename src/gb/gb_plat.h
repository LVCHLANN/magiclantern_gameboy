// What the Game Boy front end needs from the machine it runs on.
// gb_camera.c provides it on the Canon 200D; test/gb_mac.c provides it on a computer for testing.
#ifndef GB_PLAT_H
#define GB_PLAT_H
#include <stdint.h>

// held buttons
#define BTN_RIGHT  0x01
#define BTN_LEFT   0x02
#define BTN_UP     0x04
#define BTN_DOWN   0x08
#define BTN_A      0x10 // DISP
#define BTN_B      0x20 // touchscreen
#define BTN_SET    0x40

// buttons the camera only reports presses for: each has a counter that goes up once per press
enum { TAP_START, TAP_SELECT, TAP_COUNT }; // INFO, MENU

uint32_t plat_us(void);                  // microseconds, wraps
void plat_sleep_ms(int ms);              // a multiple of 10
uint32_t *plat_screen(void);             // 960x540, 32-bit ARGB; the LCD shows 720x480 at (120,30)
void plat_show(void);                    // sends the screen to the LCD, and waits
void plat_show_start(void);              // starts sending it and returns at once, where the machine can
void plat_show_wait(void);               // waits for plat_show_start to finish: then the screen can be drawn on again
int plat_held(void);                     // BTN_* bits
uint32_t plat_taps(int which);           // TAP_* counter
int plat_quit(void);                     // 1 once the user asked to quit

// files; paths like "B:/GB/NAME.GB"
int plat_list(const char *dir, char (*names)[32], int max); // file names in dir, returns how many
int plat_size(const char *path);         // -1 if missing
int plat_read(const char *path, void *dst, int max); // bytes read, -1 on error
int plat_write(const char *path, const void *src, int len); // 0 on success
void plat_mkdir(const char *path);
void plat_clock(int *year, int *month, int *day, int *hour, int *min, int *sec);

// memory for the game, at least 4 MB: written through 'load', read through 'run'
// (on the camera: the same memory, uncached for the card and cached for the emulator)
uint8_t *plat_rom_load(void);
const uint8_t *plat_rom_run(void);
void plat_rom_loaded(int size);         // between loading and running

void plat_note(const char *line);        // to GBLOG.TXT
#endif
