#if defined(__linux__) && !defined(__ANDROID__)
#define _GNU_SOURCE
#include <math.h>
#include "rt.h"
extern uint8_t rt_input_keys[256];
extern int32_t rt_input_mouse[3];
extern uint8_t rt_input_buttons[8];

#include <SDL2/SDL.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

static void *guest_base;
static size_t guest_size;
static const char *log_path;
static FILE *log_file;
static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;

static pid_t gettid_linux(void) { return (pid_t)syscall(SYS_gettid); }

void host_init(const char *path)
{
    log_path = path;
    if (path) log_file = fopen(path, "w");
}

void host_log_write(const char *line)
{
    pthread_mutex_lock(&log_lock);
    fputs(line, stderr);
    fputc('\n', stderr);
    if (log_file) {
        fputs(line, log_file);
        fputc('\n', log_file);
        fflush(log_file);
    }
    pthread_mutex_unlock(&log_lock);
}

uint64_t host_ticks_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

void host_sleep_ms(uint32_t ms)
{
    if (ms == 0) { sched_yield(); return; }
    struct timespec ts = { .tv_sec = ms / 1000u, .tv_nsec = (long)(ms % 1000u) * 1000000L };
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
}

uint32_t host_thread_id(void) { return (uint32_t)gettid_linux(); }

void *host_reserve(size_t size)
{
    void *p = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

int host_commit(void *p, size_t size) { return mprotect(p, size, PROT_READ | PROT_WRITE) == 0; }
struct HostMutex { pthread_mutex_t m; };
HostMutex *host_mutex_new(void) {
    HostMutex *m = malloc(sizeof *m);
    pthread_mutexattr_t a; pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&m->m, &a); pthread_mutexattr_destroy(&a);
    return m;
}
void host_lock(HostMutex *m) { pthread_mutex_lock(&m->m); }
void host_unlock(HostMutex *m) { pthread_mutex_unlock(&m->m); }
struct HostCond { pthread_cond_t c; };
HostCond *host_cond_new(void) {
    HostCond *c = malloc(sizeof *c);
    pthread_condattr_t a; pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(&c->c, &a); pthread_condattr_destroy(&a);
    return c;
}
int host_cond_wait(HostCond *c, HostMutex *m, uint32_t ms) {
    if (ms == 0xFFFFFFFFu) return pthread_cond_wait(&c->c, &m->m) == 0;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_sec += ms / 1000u; ts.tv_nsec += (long)(ms % 1000u) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    return pthread_cond_timedwait(&c->c, &m->m, &ts) == 0;
}
void host_cond_broadcast(HostCond *c) { pthread_cond_broadcast(&c->c); }
static void *th_wrap(void *a) { void **p = a; void (*fn)(void *) = p[0]; void *arg = p[1]; free(p); fn(arg); return NULL; }
int host_thread_start(void (*fn)(void *), void *arg) {
    pthread_t t; pthread_attr_t a; pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 8u << 20); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    void **p = malloc(2 * sizeof(void *)); p[0] = fn; p[1] = arg;
    int ok = pthread_create(&t, &a, th_wrap, p) == 0; pthread_attr_destroy(&a);
    if (!ok) free(p); return ok;
}
uint64_t host_filetime(void) {
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    return ((uint64_t)ts.tv_sec + 11644473600ull) * 10000000ull + (uint64_t)ts.tv_nsec / 100u;
}

int host_decommit(void *addr, size_t size)
{
    madvise(addr, size, MADV_DONTNEED);
    return mprotect(addr, size, PROT_NONE) == 0;
}

void host_flush_icache(void *addr, size_t size) { __builtin___clear_cache((char *)addr, (char *)addr + size); }

void host_set_guest_region(void *base, size_t size) { guest_base = base; guest_size = size; }

static void on_fault(int sig, siginfo_t *info, void *uc)
{
    uintptr_t pc = (uintptr_t)((ucontext_t *)uc)->uc_mcontext.gregs[REG_RIP];
    uintptr_t addr = (uintptr_t)info->si_addr;
    Dl_info dli;
    uintptr_t image = dladdr((void *)pc, &dli) ? (uintptr_t)dli.dli_fbase : 0;
    const char *kind = "host";
    if (guest_base && addr >= (uintptr_t)guest_base && addr < (uintptr_t)guest_base + guest_size) {
        addr -= (uintptr_t)guest_base;
        kind = "guest";
    }
    rt_fatal("fatal signal %d (%s addr %#zx, pc %#zx)", sig, kind, addr, pc);
    _exit(128 + sig);
}

void host_install_fault_handler(void)
{
    static uint8_t alt[65536];
    stack_t ss = {.ss_sp = alt, .ss_size = sizeof alt};
    sigaltstack(&ss, NULL);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
}

static SDL_Window *main_sdl_win, *splash_sdl_win;
static int want_initial_fs;
static int want_initial_fs;
void host_wait_window(void) {}
static void ensure_sdl(void);

void *host_d3d9_create(uint32_t sdk_version)
{
    ensure_sdl();
    setenv("DXVK_WSI_DRIVER", "SDL2", 0);
    void *lib = dlopen("./libdxvk_d3d9.so", RTLD_NOW);
    if (!lib) lib = dlopen("libdxvk_d3d9.so", RTLD_NOW);
    if (!lib) { rt_log("Direct3D 9: libdxvk_d3d9.so not available (%s)", dlerror()); return NULL; }
    void *(*create)(uint32_t) = (void *(*)(uint32_t))dlsym(lib, "Direct3DCreate9");
    return create ? create(sdk_version) : NULL;
}

typedef struct { void *hwnd; uint32_t msg, wp, lp, time; } HostMsg;
typedef struct MsgQueue { pid_t tid; HostMsg q[512]; int head, n; struct MsgQueue *next; } MsgQueue;
static pthread_mutex_t mq_lock = PTHREAD_MUTEX_INITIALIZER;
static MsgQueue *queues;
static __thread MsgQueue *my_queue;

typedef struct { int used; pid_t owner; SDL_Window *sdl; } HostWindow;
static HostWindow windows[16];
static int sdl_inited;
static SDL_GameController *pads[4];
static int mouse_captured;

static void ensure_sdl(void)
{
    if (sdl_inited) return;
    setenv("SDL_AUDIODRIVER", "pipewire", 0);
    SDL_SetHint("SDL_JOYSTICK_HIDAPI_PS5_RUMBLE", "1");
    SDL_SetHint("SDL_JOYSTICK_HIDAPI_SWITCH", "1");
    SDL_SetHint("SDL_JOYSTICK_HIDAPI_SWITCH_HOME_LED", "0");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER | SDL_INIT_HAPTIC) != 0)
        rt_fatal("SDL_Init failed: %s", SDL_GetError());
    sdl_inited = 1;
    for (int i = 0; i < SDL_NumJoysticks() && i < 4; i++)
        if (SDL_IsGameController(i)) pads[i] = SDL_GameControllerOpen(i);
}

static MsgQueue *queue_of(pid_t tid)
{
    for (MsgQueue *q = queues; q; q = q->next) if (q->tid == tid) return q;
    MsgQueue *q = calloc(1, sizeof *q);
    q->tid = tid; q->next = queues; queues = q;
    return q;
}

static int post_to(pid_t tid, void *hwnd, uint32_t msg, uint32_t wp, uint32_t lp)
{
    pthread_mutex_lock(&mq_lock);
    MsgQueue *q = queue_of(tid);
    int ok = q->n < 512;
    if (ok) {
        HostMsg *m = &q->q[(q->head + q->n) % 512];
        m->hwnd = hwnd; m->msg = msg; m->wp = wp; m->lp = lp;
        m->time = (uint32_t)(host_ticks_ns() / 1000000u);
        q->n++;
    }
    pthread_mutex_unlock(&mq_lock);
    return ok;
}

void *host_window_create(int w, int h, const char *title)
{
    ensure_sdl();
    for (int i = 0; i < 16; i++) {
        if (!windows[i].used) {
            uint32_t flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | (i == 0 ? 0 : SDL_WINDOW_HIDDEN);
            SDL_Window *sw = SDL_CreateWindow(title ? title : "Mirror's Edge",
                SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w > 0 ? w : 640, h > 0 ? h : 360, flags);
            if (!sw) rt_fatal("SDL_CreateWindow failed: %s", SDL_GetError());
            windows[i].used = 1; windows[i].owner = gettid_linux(); windows[i].sdl = sw;
            if (i == 0) {
                main_sdl_win = sw;
                SDL_StartTextInput();
                SDL_Surface *bmp = SDL_LoadBMP("../TdGame/Splash/PC/Splash.bmp");
                if (!bmp) bmp = SDL_LoadBMP("TdGame/Splash/PC/Splash.bmp");
                if (bmp) {
                    splash_sdl_win = SDL_CreateWindow("Mirror's Edge",
                        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, bmp->w, bmp->h, SDL_WINDOW_BORDERLESS | SDL_WINDOW_ALWAYS_ON_TOP);
                    if (splash_sdl_win) {
                        SDL_Surface *ws = SDL_GetWindowSurface(splash_sdl_win);
                        if (ws) { SDL_BlitSurface(bmp, NULL, ws, NULL); SDL_UpdateWindowSurface(splash_sdl_win); }
                    }
                    SDL_FreeSurface(bmp);
                }
            }
            return sw;
        }
    }
    return NULL;
}

static HostWindow *find_win(SDL_Window *sw)
{
    for (int i = 0; i < 16; i++) if (windows[i].used && windows[i].sdl == sw) return &windows[i];
    return windows[0].used ? &windows[0] : NULL;
}
extern int rt_user32_cursor_visible(void);
static int32_t rel_dx, rel_dy, virt_cx = 640, virt_cy = 360;
void host_set_cursor_pos(int32_t x, int32_t y) { virt_cx = x; virt_cy = y; }

static uint32_t sdl_scancode_to_dik(SDL_Scancode sc)
{
    switch (sc) {
    case SDL_SCANCODE_ESCAPE: return 0x01;
    case SDL_SCANCODE_1: return 0x02; case SDL_SCANCODE_2: return 0x03;
    case SDL_SCANCODE_3: return 0x04; case SDL_SCANCODE_4: return 0x05;
    case SDL_SCANCODE_5: return 0x06; case SDL_SCANCODE_6: return 0x07;
    case SDL_SCANCODE_7: return 0x08; case SDL_SCANCODE_8: return 0x09;
    case SDL_SCANCODE_9: return 0x0A; case SDL_SCANCODE_0: return 0x0B;
    case SDL_SCANCODE_MINUS: return 0x0C; case SDL_SCANCODE_EQUALS: return 0x0D;
    case SDL_SCANCODE_BACKSPACE: return 0x0E; case SDL_SCANCODE_TAB: return 0x0F;
    case SDL_SCANCODE_Q: return 0x10; case SDL_SCANCODE_W: return 0x11;
    case SDL_SCANCODE_E: return 0x12; case SDL_SCANCODE_R: return 0x13;
    case SDL_SCANCODE_T: return 0x14; case SDL_SCANCODE_Y: return 0x15;
    case SDL_SCANCODE_U: return 0x16; case SDL_SCANCODE_I: return 0x17;
    case SDL_SCANCODE_O: return 0x18; case SDL_SCANCODE_P: return 0x19;
    case SDL_SCANCODE_LEFTBRACKET: return 0x1A; case SDL_SCANCODE_RIGHTBRACKET: return 0x1B;
    case SDL_SCANCODE_RETURN: return 0x1C; case SDL_SCANCODE_LCTRL: return 0x1D;
    case SDL_SCANCODE_A: return 0x1E; case SDL_SCANCODE_S: return 0x1F;
    case SDL_SCANCODE_D: return 0x20; case SDL_SCANCODE_F: return 0x21;
    case SDL_SCANCODE_G: return 0x22; case SDL_SCANCODE_H: return 0x23;
    case SDL_SCANCODE_J: return 0x24; case SDL_SCANCODE_K: return 0x25;
    case SDL_SCANCODE_L: return 0x26; case SDL_SCANCODE_SEMICOLON: return 0x27;
    case SDL_SCANCODE_APOSTROPHE: return 0x28; case SDL_SCANCODE_GRAVE: return 0x29;
    case SDL_SCANCODE_LSHIFT: return 0x2A; case SDL_SCANCODE_BACKSLASH: return 0x2B;
    case SDL_SCANCODE_Z: return 0x2C; case SDL_SCANCODE_X: return 0x2D;
    case SDL_SCANCODE_C: return 0x2E; case SDL_SCANCODE_V: return 0x2F;
    case SDL_SCANCODE_B: return 0x30; case SDL_SCANCODE_N: return 0x31;
    case SDL_SCANCODE_M: return 0x32; case SDL_SCANCODE_COMMA: return 0x33;
    case SDL_SCANCODE_PERIOD: return 0x34; case SDL_SCANCODE_SLASH: return 0x35;
    case SDL_SCANCODE_RSHIFT: return 0x36; case SDL_SCANCODE_KP_MULTIPLY: return 0x37;
    case SDL_SCANCODE_LALT: return 0x38; case SDL_SCANCODE_SPACE: return 0x39;
    case SDL_SCANCODE_CAPSLOCK: return 0x3A;
    case SDL_SCANCODE_F1: return 0x3B; case SDL_SCANCODE_F2: return 0x3C;
    case SDL_SCANCODE_F3: return 0x3D; case SDL_SCANCODE_F4: return 0x3E;
    case SDL_SCANCODE_F5: return 0x3F; case SDL_SCANCODE_F6: return 0x40;
    case SDL_SCANCODE_F7: return 0x41; case SDL_SCANCODE_F8: return 0x42;
    case SDL_SCANCODE_F9: return 0x43; case SDL_SCANCODE_F10: return 0x44;
    case SDL_SCANCODE_NUMLOCKCLEAR: return 0x45; case SDL_SCANCODE_SCROLLLOCK: return 0x46;
    case SDL_SCANCODE_KP_7: return 0x47; case SDL_SCANCODE_KP_8: return 0x48;
    case SDL_SCANCODE_KP_9: return 0x49; case SDL_SCANCODE_KP_MINUS: return 0x4A;
    case SDL_SCANCODE_KP_4: return 0x4B; case SDL_SCANCODE_KP_5: return 0x4C;
    case SDL_SCANCODE_KP_6: return 0x4D; case SDL_SCANCODE_KP_PLUS: return 0x4E;
    case SDL_SCANCODE_KP_1: return 0x4F; case SDL_SCANCODE_KP_2: return 0x50;
    case SDL_SCANCODE_KP_3: return 0x51; case SDL_SCANCODE_KP_0: return 0x52;
    case SDL_SCANCODE_KP_PERIOD: return 0x53;
    case SDL_SCANCODE_F11: return 0x57; case SDL_SCANCODE_F12: return 0x58;
    case SDL_SCANCODE_KP_ENTER: return 0x9C; case SDL_SCANCODE_RCTRL: return 0x9D;
    case SDL_SCANCODE_KP_DIVIDE: return 0xB5; case SDL_SCANCODE_RALT: return 0xB8;
    case SDL_SCANCODE_HOME: return 0xC7; case SDL_SCANCODE_UP: return 0xC8;
    case SDL_SCANCODE_PAGEUP: return 0xC9; case SDL_SCANCODE_LEFT: return 0xCB;
    case SDL_SCANCODE_RIGHT: return 0xCD; case SDL_SCANCODE_END: return 0xCF;
    case SDL_SCANCODE_DOWN: return 0xD0; case SDL_SCANCODE_PAGEDOWN: return 0xD1;
    case SDL_SCANCODE_INSERT: return 0xD2; case SDL_SCANCODE_DELETE: return 0xD3;
    default: return 0;
    }
}
static uint32_t sdl_sym_to_vk(SDL_Keycode sym)
{
    if (sym >= 'a' && sym <= 'z') return (uint32_t)(sym - 32);
    if ((sym >= '0' && sym <= '9') || (sym >= 'A' && sym <= 'Z')) return (uint32_t)sym;
    if (sym >= SDLK_F1 && sym <= SDLK_F12) return 0x70u + (uint32_t)(sym - SDLK_F1);
    switch (sym) {
    case SDLK_RETURN: case SDLK_KP_ENTER: return 0x0D;
    case SDLK_ESCAPE: return 0x1B; case SDLK_BACKSPACE: return 0x08;
    case SDLK_TAB: return 0x09; case SDLK_SPACE: return 0x20;
    case SDLK_LSHIFT: return 0xA0; case SDLK_RSHIFT: return 0xA1;
    case SDLK_LCTRL: return 0xA2; case SDLK_RCTRL: return 0xA3;
    case SDLK_LALT: return 0xA4; case SDLK_RALT: return 0xA5;
    case SDLK_CAPSLOCK: return 0x14;
    case SDLK_PAGEUP: return 0x21; case SDLK_PAGEDOWN: return 0x22;
    case SDLK_END: return 0x23; case SDLK_HOME: return 0x24;
    case SDLK_LEFT: return 0x25; case SDLK_UP: return 0x26;
    case SDLK_RIGHT: return 0x27; case SDLK_DOWN: return 0x28;
    case SDLK_INSERT: return 0x2D; case SDLK_DELETE: return 0x2E;
    case SDLK_BACKQUOTE: return 0xC0; case SDLK_MINUS: return 0xBD;
    case SDLK_EQUALS: return 0xBB; case SDLK_LEFTBRACKET: return 0xDB;
    case SDLK_RIGHTBRACKET: return 0xDD; case SDLK_BACKSLASH: return 0xDC;
    case SDLK_SEMICOLON: return 0xBA; case SDLK_QUOTE: return 0xDE;
    case SDLK_COMMA: return 0xBC; case SDLK_PERIOD: return 0xBE;
    case SDLK_SLASH: return 0xBF; default: return 0;
    }
}

static int fov_overlay_f8, fov_overlay_lmb, fov_overlay_open_flag;
void rt_host_set_fov_overlay_open(int v) { fov_overlay_open_flag = v; }
int rt_host_fov_overlay_toggle(void) { return fov_overlay_f8; }
int rt_host_fov_overlay_open(void) { return fov_overlay_open_flag; }
int rt_host_fov_overlay_lmb(void) { return fov_overlay_lmb; }

static void pump_sdl(void)
{
    if (!sdl_inited) return;
    if (want_initial_fs && main_sdl_win) {
        want_initial_fs = 0;
        SDL_SetWindowFullscreen(main_sdl_win, SDL_WINDOW_FULLSCREEN_DESKTOP);
    }
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        HostWindow *hw = windows[0].used ? &windows[0] : NULL;
        if (!hw) continue;
        switch (ev.type) {
        case SDL_QUIT: post_to(hw->owner, NULL, 0x0012, 0, 0); break;
        case SDL_WINDOWEVENT:
            if (ev.window.event == SDL_WINDOWEVENT_CLOSE) post_to(hw->owner, hw->sdl, 0x0010, 0, 0);
            else if (ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
                post_to(hw->owner, hw->sdl, 0x0005, 0, (uint32_t)(ev.window.data1 & 0xFFFF) | ((uint32_t)ev.window.data2 << 16));
            break;
        case SDL_KEYDOWN:
            if (!ev.key.repeat && (ev.key.keysym.mod & KMOD_ALT) && (ev.key.keysym.sym == SDLK_RETURN || ev.key.keysym.sym == SDLK_KP_ENTER)) {
                SDL_Window *w = main_sdl_win ? main_sdl_win : hw->sdl;
                if (w) {
                    if (SDL_GetWindowFlags(w) & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP)) {
                        SDL_SetWindowFullscreen(w, 0); SDL_SetWindowBordered(w, SDL_TRUE);
                        SDL_SetWindowSize(w, 1280, 720); SDL_SetWindowPosition(w, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
                    } else SDL_SetWindowFullscreen(w, SDL_WINDOW_FULLSCREEN_DESKTOP);
                }
                break;
            }
            if (!ev.key.repeat && ev.key.keysym.sym == SDLK_F1) { fov_overlay_f8 = !fov_overlay_f8; break; }
            /* fallthrough */
        case SDL_KEYUP: {
            int down = (ev.type == SDL_KEYDOWN);
            uint32_t dik = sdl_scancode_to_dik(ev.key.keysym.scancode);
            if (dik) rt_input_keys[dik] = down ? 0x80 : 0;
            uint32_t vk = sdl_sym_to_vk(ev.key.keysym.sym);
            if (vk) post_to(hw->owner, hw->sdl, down ? 0x0100 : 0x0101, vk, down ? 1u : 0xC0000001u);
            break;
        }
        case SDL_TEXTINPUT:
            for (const char *p = ev.text.text; *p; p++)
                if ((unsigned char)*p >= 0x20 && (unsigned char)*p < 0x7F) post_to(hw->owner, hw->sdl, 0x0102, (uint8_t)*p, 1);
            break;
        case SDL_MOUSEMOTION: {
            extern void d3d_get_bb_size(int *w, int *h);
            int ww = 1280, wh = 720, bw = 2560, bh = 1440;
            SDL_GetWindowSize(hw->sdl, &ww, &wh); d3d_get_bb_size(&bw, &bh);
            if (ww <= 0) ww = bw;
            if (wh <= 0) wh = bh;
            rel_dx += ev.motion.xrel; rel_dy += ev.motion.yrel;
            extern void rt_fi_accum_mouse(int32_t dx, int32_t dy);
            rt_fi_accum_mouse(ev.motion.xrel, ev.motion.yrel);
            virt_cx += (ev.motion.xrel * bw) / ww; virt_cy += (ev.motion.yrel * bh) / wh;
            if (virt_cx < 0) virt_cx = 0;
            if (virt_cy < 0) virt_cy = 0;
            if (virt_cx >= bw) virt_cx = bw - 1;
            if (virt_cy >= bh) virt_cy = bh - 1;
            post_to(hw->owner, hw->sdl, 0x0200, 0, (uint32_t)(virt_cx & 0xFFFF) | ((uint32_t)virt_cy << 16));
            break;
        }
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP: {
            int down = (ev.type == SDL_MOUSEBUTTONDOWN);
            if (ev.button.button == SDL_BUTTON_LEFT) fov_overlay_lmb = down;
            if (rt_host_fov_overlay_open()) break;
            int idx = ev.button.button == SDL_BUTTON_LEFT ? 0 : ev.button.button == SDL_BUTTON_RIGHT ? 1 : ev.button.button == SDL_BUTTON_MIDDLE ? 2 : -1;
            if (idx >= 0) rt_input_buttons[idx] = down ? 0x80 : 0;
            uint32_t msg = idx == 0 ? (down ? 0x0201 : 0x0202) : idx == 1 ? (down ? 0x0204 : 0x0205) : idx == 2 ? (down ? 0x0207 : 0x0208) : 0;
            if (msg) post_to(hw->owner, hw->sdl, msg, 0, (uint32_t)(virt_cx & 0xFFFF) | ((uint32_t)virt_cy << 16));
            break;
        }
        case SDL_CONTROLLERDEVICEADDED: {
            int j = ev.cdevice.which;
            if (SDL_IsGameController(j)) {
                SDL_GameController *nc = SDL_GameControllerOpen(j);
                if (nc) {
                    int placed = 0;
                    for (int k = 0; k < 4; k++) {
                        if (pads[k] == nc) { placed = 1; break; }
                    }
                    if (!placed) {
                        for (int k = 0; k < 4; k++) {
                            if (!pads[k] || !SDL_GameControllerGetAttached(pads[k])) {
                                if (pads[k]) SDL_GameControllerClose(pads[k]);
                                pads[k] = nc;
                                rt_log("Gamepad: connected '%s' on slot %d", SDL_GameControllerName(nc), k);
                                placed = 1; break;
                            }
                        }
                    }
                    if (!placed) SDL_GameControllerClose(nc);
                }
            }
            break;
        }
        case SDL_CONTROLLERDEVICEREMOVED: {
            SDL_JoystickID id = ev.cdevice.which;
            for (int k = 0; k < 4; k++) {
                if (pads[k] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[k])) == id) {
                    rt_log("Gamepad: disconnected slot %d", k);
                    SDL_GameControllerClose(pads[k]);
                    pads[k] = NULL;
                }
            }
            break;
        }
        case SDL_MOUSEWHEEL:
            rt_input_mouse[2] += ev.wheel.y * 120;
            post_to(hw->owner, hw->sdl, 0x020A, (uint32_t)(ev.wheel.y * 120) << 16, (uint32_t)(virt_cx & 0xFFFF) | ((uint32_t)virt_cy << 16));
            break;
        }
    }
}
int host_peek_message(void **hwnd, uint32_t *msg, uint32_t *wp, uint32_t *lp, uint32_t *time, int32_t *x, int32_t *y, int remove)
{
    if (windows[0].used && windows[0].owner == gettid_linux()) pump_sdl();
    pthread_mutex_lock(&mq_lock);
    MsgQueue *q = my_queue ? my_queue : (my_queue = queue_of(gettid_linux()));
    int got = 0;
    if (q->n > 0) {
        HostMsg *m = &q->q[q->head];
        *hwnd = m->hwnd; *msg = m->msg; *wp = m->wp; *lp = m->lp; *time = m->time;
        *x = (int32_t)(int16_t)(m->lp & 0xFFFF);
        *y = (int32_t)(int16_t)(m->lp >> 16);
        if (remove) { q->head = (q->head + 1) % 512; q->n--; }
        got = 1;
    }
    pthread_mutex_unlock(&mq_lock);
    return got;
}

void host_translate_last(void) {}
void host_dispatch_last(void) {}
void host_validate(void *hwnd) { (void)hwnd; }
int host_post_message(void *hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
void host_post_quit(int code);
uint32_t host_def_window_proc(void *hwnd, uint32_t msg, uint32_t wp, uint32_t lp)
{
    if (msg == 0x0010) { host_post_message(hwnd, 0x0002, 0, 0); host_post_quit(0); }
    (void)wp; (void)lp; return 0;
}

void host_promote_main_window(void *hwnd)
{
    if (splash_sdl_win) { SDL_DestroyWindow(splash_sdl_win); splash_sdl_win = NULL; }
    if (hwnd) main_sdl_win = (SDL_Window *)hwnd;
    want_initial_fs = 1;
}

void host_window_show(void *hwnd, int show)
{
    if (!hwnd || hwnd != main_sdl_win) return;
    if (show) SDL_ShowWindow((SDL_Window *)hwnd);
    else SDL_HideWindow((SDL_Window *)hwnd);
}

int host_post_message(void *hwnd, uint32_t msg, uint32_t wp, uint32_t lp)
{
    HostWindow *w = find_win((SDL_Window *)hwnd);
    return post_to(w ? w->owner : gettid_linux(), hwnd, msg, wp, lp);
}
int host_post_thread_message(uint32_t host_tid, uint32_t msg, uint32_t wp, uint32_t lp)
{
    return post_to((pid_t)host_tid, NULL, msg, wp, lp);
}
void host_post_quit(int code) { post_to(gettid_linux(), NULL, 0x0012, (uint32_t)code, 0); }

void *host_focus_window(void)
{
    if (!main_sdl_win) return NULL;
    return (SDL_GetWindowFlags(main_sdl_win) & SDL_WINDOW_INPUT_FOCUS) ? main_sdl_win : NULL;
}
void *host_foreground_window(void) { return host_focus_window(); }

int host_mouse_poll(int32_t *dx, int32_t *dy, uint8_t *buttons)
{
    if (windows[0].used && windows[0].owner == gettid_linux()) pump_sdl();
    int want_capture = main_sdl_win && host_focus_window() && !rt_user32_cursor_visible() && !rt_host_fov_overlay_open();
    if (!want_capture) {
        if (mouse_captured) { SDL_SetRelativeMouseMode(SDL_FALSE); SDL_ShowCursor(SDL_ENABLE); mouse_captured = 0; }
        *dx = *dy = 0; rel_dx = rel_dy = 0; buttons[0] = buttons[1] = buttons[2] = 0;
        return 0;
    }
    if (!mouse_captured) { SDL_SetRelativeMouseMode(SDL_TRUE); SDL_ShowCursor(SDL_DISABLE); mouse_captured = 1; }
    *dx = rel_dx; *dy = rel_dy; rel_dx = rel_dy = 0;
    buttons[0] = rt_input_buttons[0]; buttons[1] = rt_input_buttons[1]; buttons[2] = rt_input_buttons[2];
    return 1;
}

uint32_t host_pad_get(uint32_t index, uint8_t state[16])
{
    if (index >= 4) return 1167u;
    if (!pads[index] || !SDL_GameControllerGetAttached(pads[index])) {
        if (pads[index]) { SDL_GameControllerClose(pads[index]); pads[index] = NULL; }
        int nj = SDL_NumJoysticks();
        for (int j = 0; j < nj; j++) {
            if (SDL_IsGameController(j)) {
                SDL_GameController *nc = SDL_GameControllerOpen(j);
                if (nc) {
                    int dup = 0;
                    for (int k = 0; k < 4; k++) if (pads[k] == nc) dup = 1;
                    if (!dup) { pads[index] = nc; break; }
                }
            }
        }
        if (!pads[index] || !SDL_GameControllerGetAttached(pads[index])) return 1167u;
    }
    SDL_GameController *gc = pads[index];
    static uint32_t packet[4]; packet[index]++;
    uint16_t btns = 0;
    if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_UP)) btns |= 0x0001;
    if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_DOWN)) btns |= 0x0002;
    if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_LEFT)) btns |= 0x0004;
    if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) btns |= 0x0008;
    if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_START)) btns |= 0x0010;
    if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_BACK)) btns |= 0x0020;
    if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_LEFTSTICK)) btns |= 0x0040;
    if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_RIGHTSTICK)) btns |= 0x0080;
    if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_LEFTSHOULDER)) btns |= 0x0100;
    if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) btns |= 0x0200;
    if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_A)) btns |= 0x1000;
    if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_B)) btns |= 0x2000;
    if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_X)) btns |= 0x4000;
    if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_Y)) btns |= 0x8000;
    uint8_t lt = (uint8_t)(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERLEFT) >> 7);
    uint8_t rt = (uint8_t)(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) >> 7);
    int raw_lx = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTX);
    int raw_ly = -SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTY);
    int raw_rx = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_RIGHTX);
    int raw_ry = -SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_RIGHTY);
    if (raw_ly > 32767) raw_ly = 32767;
    if (raw_ry > 32767) raw_ry = 32767;
    float lmag = sqrtf((float)raw_lx * raw_lx + (float)raw_ly * raw_ly);
    if (lmag < 5500.0f) { raw_lx = 0; raw_ly = 0; }
    else {
        float sc = (lmag - 5500.0f) / (32767.0f - 5500.0f) * (32767.0f / lmag);
        if (sc > 1.0f) sc = 1.0f;
        raw_lx = (int)(raw_lx * sc); raw_ly = (int)(raw_ly * sc);
    }
    float rmag = sqrtf((float)raw_rx * raw_rx + (float)raw_ry * raw_ry);
    if (rmag < 6500.0f) { raw_rx = 0; raw_ry = 0; }
    else {
        float sc = (rmag - 6500.0f) / (32767.0f - 6500.0f) * (32767.0f / rmag);
        if (sc > 1.0f) sc = 1.0f;
        raw_rx = (int)(raw_rx * sc); raw_ry = (int)(raw_ry * sc);
    }
    int16_t lx = (int16_t)(raw_lx > 32767 ? 32767 : (raw_lx < -32768 ? -32768 : raw_lx));
    int16_t ly = (int16_t)(raw_ly > 32767 ? 32767 : (raw_ly < -32768 ? -32768 : raw_ly));
    int16_t rx = (int16_t)(raw_rx > 32767 ? 32767 : (raw_rx < -32768 ? -32768 : raw_rx));
    int16_t ry = (int16_t)(raw_ry > 32767 ? 32767 : (raw_ry < -32768 ? -32768 : raw_ry));
    memcpy(state, &packet[index], 4); memcpy(state + 4, &btns, 2);
    state[6] = lt; state[7] = rt;
    memcpy(state + 8, &lx, 2); memcpy(state + 10, &ly, 2);
    memcpy(state + 12, &rx, 2); memcpy(state + 14, &ry, 2);
    return 0;
}
static SDL_Haptic *pad_haptic[4];
static SDL_GameController *pad_haptic_owner[4];
static uint32_t impulse_until;

void host_pad_impulse(uint16_t low_freq, uint16_t high_freq, uint32_t ms)
{
    if (!pads[0] || !SDL_GameControllerGetAttached(pads[0])) return;
    impulse_until = SDL_GetTicks() + ms;
    if (SDL_GameControllerRumble(pads[0], low_freq, high_freq, ms) != 0) {
        SDL_Joystick *joy = SDL_GameControllerGetJoystick(pads[0]);
        if (joy) SDL_JoystickRumble(joy, low_freq, high_freq, ms);
    }
}

uint32_t host_pad_rumble(uint32_t index, uint16_t left, uint16_t right)
{
    if (index >= 4 || !pads[index]) return 1167u;
    if (index == 0 && left == 0 && right == 0 && (int32_t)(impulse_until - SDL_GetTicks()) > 0) return 0;
    if (SDL_GameControllerRumble(pads[index], left, right, 120) == 0) return 0;
    SDL_Joystick *joy = SDL_GameControllerGetJoystick(pads[index]);
    if (joy && SDL_JoystickRumble(joy, left, right, 120) == 0) return 0;
    if (joy) {
        if (pad_haptic_owner[index] != pads[index]) {
            if (pad_haptic[index]) { SDL_HapticClose(pad_haptic[index]); pad_haptic[index] = NULL; }
            pad_haptic_owner[index] = pads[index];
            pad_haptic[index] = SDL_HapticOpenFromJoystick(joy);
            if (pad_haptic[index]) SDL_HapticRumbleInit(pad_haptic[index]);
        }
        if (pad_haptic[index]) {
            float str = (float)(left > right ? left : right) / 65535.0f;
            if (str > 0.01f) SDL_HapticRumblePlay(pad_haptic[index], str, 120);
            else SDL_HapticRumbleStop(pad_haptic[index]);
        }
    }
    return 0;
}

void host_pad_haptic(uint32_t index, uint16_t low_freq, uint16_t high_freq, uint32_t ms)
{
    if (index >= 4 || !pads[index]) return;
    SDL_GameControllerRumble(pads[index], low_freq, high_freq, ms);
}

static int resolve_ci(const char *path, char *out, size_t n)
{
    struct stat st;
    if (stat(path, &st) == 0) { snprintf(out, n, "%s", path); return 1; }
    char buf[4096];
    snprintf(buf, sizeof buf, "%s", path);
    out[0] = 0;
    char *p = buf;
    if (*p == '/') { strcpy(out, "/"); p++; }
    while (*p) {
        char *slash = strchr(p, '/');
        if (slash) *slash = 0;
        if (!*p) { if (slash) { p = slash + 1; continue; } else break; }
        char cand[4096];
        snprintf(cand, sizeof cand, "%s%s%s", out, (*out && out[strlen(out) - 1] != '/') ? "/" : "", p);
        if (stat(cand, &st) == 0) {
            snprintf(out, n, "%s", cand);
        } else {
            DIR *d = opendir(*out ? out : ".");
            int found = 0;
            if (d) {
                struct dirent *e;
                while ((e = readdir(d))) {
                    if (strcasecmp(e->d_name, p) == 0) {
                        snprintf(out + strlen(out), n - strlen(out), "%s%s",
                                 (*out && out[strlen(out) - 1] != '/') ? "/" : "", e->d_name);
                        found = 1; break;
                    }
                }
                closedir(d);
            }
            if (!found) {
                snprintf(out + strlen(out), n - strlen(out), "%s%s",
                         (*out && out[strlen(out) - 1] != '/') ? "/" : "", p);
                if (slash) {
                    snprintf(out + strlen(out), n - strlen(out), "/%s", slash + 1);
                }
                return 0;
            }
        }
        if (!slash) break;
        p = slash + 1;
    }
    return stat(out, &st) == 0;
}

int host_open(const char *path, int write, int create, int truncate)
{
    char r[4096];
    resolve_ci(path, r, sizeof r);
    int fl = write ? O_RDWR : O_RDONLY;
    if (create) fl |= O_CREAT;
    if (truncate) fl |= O_TRUNC;
    return open(r, fl, 0664);
}

void host_close(int fd) { close(fd); }
int64_t host_read(int fd, void *buf, uint32_t n) { return (int64_t)read(fd, buf, n); }
int64_t host_write(int fd, const void *buf, uint32_t n) { return (int64_t)write(fd, buf, n); }
int host_truncate(int fd, int64_t size) { return ftruncate(fd, (off_t)size) == 0; }
int64_t host_seek(int fd, int64_t off, int whence) { return (int64_t)lseek(fd, (off_t)off, whence); }

int host_stat(const char *path, int64_t *size, uint64_t *filetime)
{
    char r[4096];
    if (!resolve_ci(path, r, sizeof r)) return 0;
    struct stat st;
    if (stat(r, &st) != 0) return 0;
    if (size) *size = st.st_size;
    if (filetime) *filetime = ((uint64_t)st.st_mtim.tv_sec + 11644473600ull) * 10000000ull + (uint64_t)st.st_mtim.tv_nsec / 100u;
    return S_ISDIR(st.st_mode) ? 2 : 1;
}

int host_mkdir(const char *path) { char r[4096]; resolve_ci(path, r, sizeof r); return mkdir(r, 0775) == 0; }
int host_rmdir(const char *path) { char r[4096]; resolve_ci(path, r, sizeof r); return rmdir(r) == 0; }
int host_unlink(const char *path) { char r[4096]; resolve_ci(path, r, sizeof r); return unlink(r) == 0; }

int host_rename(const char *from, const char *to)
{
    char a[4096], b[4096];
    resolve_ci(from, a, sizeof a); resolve_ci(to, b, sizeof b);
    return rename(a, b) == 0;
}

int host_list_dir(const char *path, void (*fn)(void *u, const char *name), void *u)
{
    char r[4096];
    if (!resolve_ci(path, r, sizeof r)) return 0;
    DIR *d = opendir(r);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d))) if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) fn(u, e->d_name);
    closedir(d); return 1;
}

void host_profile_start(void) {}
static void (*audio_mix)(int16_t *out, uint32_t frames);
static SDL_AudioDeviceID audio_dev;

static void sdl_audio_cb(void *userdata, Uint8 *stream, int len)
{
    (void)userdata;
    int16_t *out = (int16_t *)stream;
    uint32_t frames = (uint32_t)len / 4u;
    while (frames > 0) {
        uint32_t k = frames > 4096 ? 4096 : frames;
        audio_mix(out, k); out += 2 * k; frames -= k;
    }
}

int host_audio_radio_active(void) { return 0; }
void host_audio_radio_push(const int16_t *lr, uint32_t frames) { (void)lr; (void)frames; }

int host_audio_start(uint32_t rate, void (*mix)(int16_t *out, uint32_t frames))
{
    ensure_sdl(); audio_mix = mix;
    SDL_AudioSpec want, have; memset(&want, 0, sizeof want);
    want.freq = (int)rate; want.format = AUDIO_S16LSB; want.channels = 2; want.samples = 256; want.callback = sdl_audio_cb;
    audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!audio_dev) { rt_log("audio: SDL_OpenAudioDevice failed: %s", SDL_GetError()); return 0; }
    SDL_PauseAudioDevice(audio_dev, 0);
    rt_log("audio: SDL2 (%s) opened %d Hz, %d channels", SDL_GetCurrentAudioDriver(), have.freq, have.channels);
    return 1;
}
static SDL_AudioDeviceID haptic_dev;
static int haptic_dev_checked;
static int16_t hap_ring[4096 * 4];
static volatile uint32_t hap_w, hap_r;

static void sdl_haptic_cb(void *userdata, Uint8 *stream, int len)
{
    (void)userdata;
    int16_t *dst = (int16_t *)stream;
    uint32_t frames = (uint32_t)len / 8u;
    uint32_t r = hap_r, w = hap_w;
    for (uint32_t i = 0; i < frames; i++) {
        if (r != w) {
            uint32_t idx = (r & 4095u) * 4u;
            dst[i * 4 + 0] = hap_ring[idx + 0];
            dst[i * 4 + 1] = hap_ring[idx + 1];
            dst[i * 4 + 2] = hap_ring[idx + 2];
            dst[i * 4 + 3] = hap_ring[idx + 3];
            r++;
        } else {
            dst[i * 4 + 0] = dst[i * 4 + 1] = dst[i * 4 + 2] = dst[i * 4 + 3] = 0;
        }
    }
    hap_r = r;
}

void host_haptic_audio_push(const int16_t *out4, uint32_t frames)
{
    static uint32_t hap_retry_ticks;
    if (haptic_dev && SDL_GetAudioDeviceStatus(haptic_dev) == SDL_AUDIO_STOPPED) {
        SDL_CloseAudioDevice(haptic_dev); haptic_dev = 0; haptic_dev_checked = 0;
    }
    if (!haptic_dev_checked || (!haptic_dev && SDL_GetTicks() - hap_retry_ticks > 2000u)) {
        hap_retry_ticks = SDL_GetTicks();
        haptic_dev_checked = 1;
        ensure_sdl();
        int n = SDL_GetNumAudioDevices(0);
        const char *match = NULL;
        for (int i = 0; i < n; i++) {
            const char *name = SDL_GetAudioDeviceName(i, 0);
            if (name && (strstr(name, "Wireless Controller") || strstr(name, "DualSense"))) {
                match = name;
                break;
            }
        }
        if (match) {
            setenv("PIPEWIRE_PROPS", "{ stream.dont-remix = true }", 1);
            setenv("PIPEWIRE_LATENCY", "128/48000", 1);
            SDL_AudioSpec want, have;
            memset(&want, 0, sizeof want);
            want.freq = 48000; want.format = AUDIO_S16LSB; want.channels = 4; want.samples = 128;
            want.callback = sdl_haptic_cb;
            haptic_dev = SDL_OpenAudioDevice(match, 0, &want, &have, 0);
            unsetenv("PIPEWIRE_PROPS"); unsetenv("PIPEWIRE_LATENCY");
            if (haptic_dev) {
                SDL_PauseAudioDevice(haptic_dev, 0);
                rt_log("Haptic: SDL2 callback opened '%s' (%d Hz, %d ch, %d samples)", match, have.freq, have.channels, have.samples);
            }
        }
    }
    if (!haptic_dev) return;
    /* Keep ringbuffer <= 256 frames (5.3ms) ahead of real-time callback */
    uint32_t w = hap_w, r = hap_r;
    if (w - r > 256u) r = w - 128u;
    for (uint32_t i = 0; i < frames; i++) {
        uint32_t idx = (w & 4095u) * 4u;
        hap_ring[idx + 0] = out4[i * 4 + 0];
        hap_ring[idx + 1] = out4[i * 4 + 1];
        hap_ring[idx + 2] = out4[i * 4 + 2];
        hap_ring[idx + 3] = out4[i * 4 + 3];
        w++;
    }
    hap_r = r;
    hap_w = w;
}

#endif
