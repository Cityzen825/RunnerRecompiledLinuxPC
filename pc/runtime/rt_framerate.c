#include "rt.h"
#include "x86rt.h"
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define MAX_SIM_STEPS_PER_FRAME 4

#define ADDR_GENGINE              0x01FFBC9Cu
#define ADDR_GWORLD               0x01FFBCA4u
#define ADDR_GDELTATIME           0x01F723E0u
#define ADDR_LP_BOVERRIDEVIEW     0x01FFB22Cu
#define ADDR_LP_OVERRIDELOCATION  0x01FFB294u
#define ADDR_LP_OVERRIDEROTATION  0x01FFB2A0u
#define ADDR_GSTATFLAGS           0x01FFB240u

#define FN_ENGINE_TICK            0x011C8150u
#define FN_WORLD_TICK             0x00B5B830u

#define RET_VIEWPORT_TICK_1       0x007C7A81u
#define RET_VIEWPORT_TICK_2       0x00ECD838u
#define RET_LEVEL_STREAM_1        0x00B4306Bu
#define RET_LEVEL_STREAM_2        0x00B74A69u
#define RET_LEVEL_STREAM_3        0x00ECE06Du

static inline int can_read(uint32_t addr, uint32_t size) {
    if (addr < 0x10000u || addr > 0x7FFF0000u) return 0;
    return rt_vm_is_committed(addr) && rt_vm_is_committed(addr + size - 1);
}

static void call_guest_thiscall_1f(X86Ctx *ctx, uint32_t fn_va, uint32_t this_ptr, float arg0) {
    uint32_t saved_ecx = ctx->ecx;
    uint32_t saved_esp = ctx->esp;
    uint32_t fbits;
    memcpy(&fbits, &arg0, 4);

    ctx->ecx = this_ptr;
    ctx->esp -= 4;
    st32(ctx->esp, fbits);
    ctx->esp -= 4;
    st32(ctx->esp, 0xDEADC0DEu);

    x86_dispatch(ctx, fn_va);

    ctx->ecx = saved_ecx;
    ctx->esp = saved_esp;
}

static double g_sim_dt = 1.0 / 62.0;
static float  g_sim_dt_f = 1.0f / 62.0f;
static double g_max_accum = 4.0 / 62.0;
static double g_accumulator = 0.0;
static int    g_seeded = 0;

static volatile int g_skip_world_tick = 0;
static volatile int g_in_simulation_tick = 0;
static volatile int g_captured_this_sim = 0;
static volatile int g_ui_ticked_this_present = 0;
static float        g_ui_real_frame_delta = 0.016f;

static int   cfg_enabled = 0;
static float cfg_tick_rate = 62.0f;
static uint32_t g_last_engine = 0;
static uint32_t g_saved_smooth_bit = 0u;
static int g_stat_fps_active = 0;
static volatile int g_stat_fps_toggle_req = 0;

typedef struct { float x, y, z, fov; int32_t pitch, yaw, roll; int valid; } CamPose;
static CamPose g_cam_prev = {0};
static CamPose g_cam_curr = {0};
static volatile int32_t g_ll_mx = 0, g_ll_my = 0;

static inline int32_t norm_rot_delta(int32_t d) {
    d &= 0xFFFF;
    if (d >= 32768) d -= 65536;
    return d;
}

static uint32_t get_camera_pov_addr(uint32_t engine) {
    if (!can_read(engine + 0x2BCu, 8)) return 0;
    uint32_t lp_data = ld32(engine + 0x2BCu);
    int32_t lp_num = (int32_t)ld32(engine + 0x2C0u);
    if (lp_num <= 0 || !can_read(lp_data, 4)) return 0;
    uint32_t lp = ld32(lp_data);
    if (!can_read(lp + 0x40u, 4)) return 0;
    uint32_t pc = ld32(lp + 0x40u);
    if (!can_read(pc + 0x2D0u, 4)) return 0;
    uint32_t cam = ld32(pc + 0x2D0u);
    if (!cam || !can_read(cam + 0x4D4u, 28)) return 0;
    return cam + 0x4D4u;
}

static void capture_camera_pose(void) {
    uint32_t pov = get_camera_pov_addr(g_last_engine);
    if (!pov) { g_cam_curr.valid = 0; return; }
    CamPose next = {0};
    memcpy(&next.x, rt_ptr(pov), 12);
    next.pitch = (int32_t)ld32(pov + 12);
    next.yaw   = (int32_t)ld32(pov + 16);
    next.roll  = (int32_t)ld32(pov + 20);
    next.fov   = ldf(pov + 24);
    next.valid = 1;

    float dx = next.x - g_cam_curr.x, dy = next.y - g_cam_curr.y, dz = next.z - g_cam_curr.z;
    if (!g_cam_curr.valid || (dx*dx + dy*dy + dz*dz) > 250000.0f) g_cam_prev = next;
    else g_cam_prev = g_cam_curr;
    g_cam_curr = next;
    __atomic_store_n(&g_ll_mx, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_ll_my, 0, __ATOMIC_RELAXED);
}

static double dbg_last_t = 0.0;
static int dbg_rf = 0, dbg_sf = 0;
static float dbg_amin = 1.0f, dbg_amax = 0.0f;

static void update_view_override(void) {
    if (can_read(ADDR_LP_BOVERRIDEVIEW, 4)) st32(ADDR_LP_BOVERRIDEVIEW, 0);
}

void rt_fi_init(void) {
    rt_log("FramerateIndependence initialized (Enabled=%d, TickRate=%.1fHz)", cfg_enabled, cfg_tick_rate);
}

int rt_fi_get_enabled(void) { return cfg_enabled; }
void rt_fi_set_enabled(int enabled) {
    cfg_enabled = enabled ? 1 : 0;
    g_seeded = 0; g_accumulator = 0.0; g_skip_world_tick = 0; g_cam_curr.valid = 0;
    if (can_read(ADDR_LP_BOVERRIDEVIEW, 4)) st32(ADDR_LP_BOVERRIDEVIEW, 0);
    rt_log("FramerateIndependence toggled: %s", cfg_enabled ? "ON" : "OFF");
}

int rt_fi_get_stat_fps(void) { return g_stat_fps_active; }
void rt_fi_toggle_stat_fps(void) { g_stat_fps_toggle_req = 1; }

int rt_fi_viewport_tick(X86Ctx *ctx) {
    if (!cfg_enabled) return 0;
    uint32_t ret_va = ld32(ctx->esp);
    if (ret_va == RET_VIEWPORT_TICK_1 || ret_va == RET_VIEWPORT_TICK_2) {
        if (g_in_simulation_tick && !g_captured_this_sim) {
            g_captured_this_sim = 1;
            capture_camera_pose();
        }
        if (g_ui_ticked_this_present) { ctx->esp += 8; return 1; }
        g_ui_ticked_this_present = 1;
        uint32_t fbits; memcpy(&fbits, &g_ui_real_frame_delta, 4);
        st32(ctx->esp + 4, fbits);
    }
    return 0;
}

int rt_fi_level_streaming(X86Ctx *ctx) {
    if (!cfg_enabled) return 0;
    uint32_t ret_va = ld32(ctx->esp);
    if ((ret_va == RET_LEVEL_STREAM_1 || ret_va == RET_LEVEL_STREAM_2 || ret_va == RET_LEVEL_STREAM_3) && g_skip_world_tick) {
        ctx->esp += 8; return 1;
    }
    return 0;
}

int rt_fi_hud_tick_special(X86Ctx *ctx) { (void)ctx; return 0; }
int rt_fi_static_tick(X86Ctx *ctx) { (void)ctx; return 0; }

int rt_fi_world_tick(X86Ctx *ctx) {
    if (!cfg_enabled) return 0;
    if (g_skip_world_tick) {
        ctx->esp += 12;
        return 1;
    }
    return 0;
}

int rt_fi_engine_tick(X86Ctx *ctx) {
    static int reenter = 0;
    uint32_t this_ptr = ctx->ecx;
    if (this_ptr) g_last_engine = this_ptr;

    if (!reenter && this_ptr && can_read(this_ptr + 0x454u, 4)) {
        uint32_t bits = ld32(this_ptr + 0x454u);
        if (cfg_enabled && (bits & 0x10u)) {
            g_saved_smooth_bit = 0x10u;
            st32(this_ptr + 0x454u, bits & ~0x10u);
        } else if (!cfg_enabled && g_saved_smooth_bit && !(bits & 0x10u)) {
            st32(this_ptr + 0x454u, bits | g_saved_smooth_bit);
        }
    }

    if (reenter || !cfg_enabled) return 0;

    uint32_t fbits = ld32(ctx->esp + 4);
    float raw_dt; memcpy(&raw_dt, &fbits, 4);

    double dt = (double)raw_dt;
    if (can_read(ADDR_GDELTATIME, 8)) {
        double gdt; memcpy(&gdt, rt_ptr(ADDR_GDELTATIME), 8);
        if (gdt > 0.0 && gdt < 1.0) dt = gdt;
    }

    g_ui_ticked_this_present = 0;
    g_ui_real_frame_delta = (float)dt;

    if (!g_seeded) { g_accumulator = g_sim_dt; g_seeded = 1; }
    else { g_accumulator += dt; if (g_accumulator > g_max_accum) g_accumulator = g_max_accum; }

    int steps = 0;
    while (g_accumulator >= g_sim_dt && steps < MAX_SIM_STEPS_PER_FRAME) {
        g_accumulator -= g_sim_dt; steps++;
        if (can_read(ADDR_LP_BOVERRIDEVIEW, 4)) st32(ADDR_LP_BOVERRIDEVIEW, 0);
        g_skip_world_tick = 0; dbg_sf++; g_in_simulation_tick = 1; g_captured_this_sim = 0;
        if (can_read(ADDR_GDELTATIME, 8)) memcpy(rt_ptr(ADDR_GDELTATIME), &g_sim_dt, 8);
        reenter = 1; call_guest_thiscall_1f(ctx, FN_ENGINE_TICK, this_ptr, g_sim_dt_f); reenter = 0;
        g_in_simulation_tick = 0;
    }

    if (steps == 0) {
        g_skip_world_tick = 1;
        reenter = 1; call_guest_thiscall_1f(ctx, FN_ENGINE_TICK, this_ptr, raw_dt); reenter = 0;
        g_skip_world_tick = 0;
    }

    ctx->esp += 8;
    return 1;
}

void rt_fi_viewport_draw(X86Ctx *ctx) {
    (void)ctx;
    if (g_stat_fps_toggle_req && can_read(ADDR_GSTATFLAGS, 4)) {
        g_stat_fps_toggle_req = 0;
        uint32_t flags = ld32(ADDR_GSTATFLAGS) ^ 0x2u;
        st32(ADDR_GSTATFLAGS, flags);
        g_stat_fps_active = (flags & 0x2u) ? 1 : 0;
    }
    update_view_override();
    dbg_rf++;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    double now = (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
    if (dbg_last_t <= 0.0) dbg_last_t = now;
    else if (now - dbg_last_t >= 3.0) {
        double el = now - dbg_last_t;
        rt_log("[FI-DBG] enabled=%d render=%.1f sim=%.1f cam=%d alpha=[%.2f..%.2f]",
               cfg_enabled, dbg_rf / el, dbg_sf / el, g_cam_curr.valid, dbg_amin, dbg_amax);
        dbg_rf = 0; dbg_sf = 0; dbg_amin = 1.0f; dbg_amax = 0.0f; dbg_last_t = now;
    }
}

int rt_fi_read_mouse(X86Ctx *ctx) { (void)ctx; return 0; }
int rt_fi_skel_update_transform(X86Ctx *ctx) { (void)ctx; return 0; }
void rt_fi_scene_prim_transform(X86Ctx *ctx) { (void)ctx; }
void rt_fi_scene_light_transform(X86Ctx *ctx) { (void)ctx; }
void rt_fi_skip_cutscene(X86Ctx *ctx) { (void)ctx; }
void rt_fi_seqact_set_position(X86Ctx *ctx) { (void)ctx; }

static void sync_first_person_meshes(X86Ctx *ctx, float ix, float iy, float iz, int32_t ip, int32_t iyw, int32_t ir);

static int cfg_latelatch = 0;
void rt_fi_accum_mouse(int32_t dx, int32_t dy) { __atomic_fetch_add(&g_ll_mx, dx, __ATOMIC_RELAXED); __atomic_fetch_add(&g_ll_my, dy, __ATOMIC_RELAXED); }

int rt_fi_get_latelatch(void) { return cfg_latelatch; }
void rt_fi_set_latelatch(int enabled) {
    if (!cfg_enabled) { cfg_latelatch = 0; return; }
    cfg_latelatch = enabled ? 1 : 0;
    rt_log("Mouse LateLatch toggled: %s", cfg_latelatch ? "ON" : "OFF");
}

static void apply_mouse_latelatch(int32_t *ipitch, int32_t *iyaw) {
    if (!cfg_latelatch || !cfg_enabled) return;
    int32_t mx = __atomic_load_n(&g_ll_mx, __ATOMIC_RELAXED);
    int32_t my = __atomic_load_n(&g_ll_my, __ATOMIC_RELAXED);
    if (mx == 0 && my == 0) return;
    if (mx > 2000) mx = 2000;
    if (mx < -2000) mx = -2000;
    if (my > 2000) my = 2000;
    if (my < -2000) my = -2000;

    float sens = 25.0f;
    float invert = -1.0f;
    if (g_last_engine && can_read(g_last_engine + 0x2BCu, 8)) {
        uint32_t lp_data = ld32(g_last_engine + 0x2BCu);
        if ((int32_t)ld32(g_last_engine + 0x2C0u) > 0 && can_read(lp_data, 4)) {
            uint32_t lp = ld32(lp_data);
            if (can_read(lp + 0x40u, 4)) {
                uint32_t pc = ld32(lp + 0x40u);
                if (can_read(pc + 0x2ECu, 4)) {
                    if ((ld32(pc + 0x2ECu) & 0x4000u) || ld8(pc + 0x2FEu)) return;
                }
                if (can_read(pc + 0x420u, 4)) {
                    uint32_t input = ld32(pc + 0x420u);
                    if (input && can_read(input + 0xE4u, 0x1Cu)) {
                        uint32_t bits = ld32(input + 0xE4u);
                        if (bits & 1u) return;
                        if (bits & 2u) invert = 1.0f;
                        float s = ldf(input + 0xF8u);
                        if (s > 0.1f && s < 500.0f) sens = s;
                    }
                }
            }
        }
    }

    float fov_scale = (g_cam_curr.fov > 1.0f) ? (g_cam_curr.fov / 90.0f) : 1.0f;
    float scale = sens * 0.22f * fov_scale;
    *iyaw += (int32_t)((float)mx * scale);
    int32_t cur_p = norm_rot_delta(*ipitch);
    int32_t new_pitch = cur_p + (int32_t)((float)my * invert * scale);
    if (new_pitch < -16384) new_pitch = -16384;
    if (new_pitch > 16384) new_pitch = 16384;
    *ipitch = new_pitch;
}

void rt_fi_calc_scene_view_post(X86Ctx *ctx, uint32_t loc_va, uint32_t rot_va) {
    (void)ctx;
    if (!cfg_enabled) return;
    if (can_read(ADDR_LP_BOVERRIDEVIEW, 4)) st32(ADDR_LP_BOVERRIDEVIEW, 0);
    if (!g_cam_curr.valid || !can_read(loc_va, 12) || !can_read(rot_va, 12)) return;

    float alpha = (float)(g_accumulator / g_sim_dt);
    if (alpha < 0.0f) alpha = 0.0f;
    if (alpha > 1.0f) alpha = 1.0f;

    float ix = g_cam_prev.x + (g_cam_curr.x - g_cam_prev.x) * alpha;
    float iy = g_cam_prev.y + (g_cam_curr.y - g_cam_prev.y) * alpha;
    float iz = g_cam_prev.z + (g_cam_curr.z - g_cam_prev.z) * alpha;
    int32_t ipitch = g_cam_prev.pitch + (int32_t)(norm_rot_delta(g_cam_curr.pitch - g_cam_prev.pitch) * alpha);
    int32_t iyaw   = g_cam_prev.yaw   + (int32_t)(norm_rot_delta(g_cam_curr.yaw   - g_cam_prev.yaw)   * alpha);
    int32_t iroll  = g_cam_prev.roll  + (int32_t)(norm_rot_delta(g_cam_curr.roll  - g_cam_prev.roll)  * alpha);

    apply_mouse_latelatch(&ipitch, &iyaw);

    (void)ix; (void)iy; (void)iz; /* keep camera origin locked to pawn so Mesh1p/LowerBody never flickers */
    st32(rot_va + 0, (uint32_t)ipitch);
    st32(rot_va + 4, (uint32_t)iyaw);
    st32(rot_va + 8, (uint32_t)iroll);
}
