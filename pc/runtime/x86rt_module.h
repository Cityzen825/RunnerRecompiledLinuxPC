/* Tables a generated module exports to the runtime (pc/tools/gen_module.py). */
#ifndef X86RT_MODULE_H
#define X86RT_MODULE_H

#include "x86rt.h"

typedef struct X86FnEntry {
    uint32_t addr; /* guest address of the function entry */
    X86Fn fn;
} X86FnEntry;

#endif

int rt_fi_engine_tick(X86Ctx *ctx);
int rt_fi_world_tick(X86Ctx *ctx);
int rt_fi_viewport_tick(X86Ctx *ctx);
int rt_fi_level_streaming(X86Ctx *ctx);
int rt_fi_hud_tick_special(X86Ctx *ctx);
int rt_fi_static_tick(X86Ctx *ctx);
int rt_fi_skel_update_transform(X86Ctx *ctx);
void rt_fi_scene_prim_transform(X86Ctx *ctx);
void rt_fi_scene_light_transform(X86Ctx *ctx);
void rt_fi_skip_cutscene(X86Ctx *ctx);
void rt_fi_seqact_set_position(X86Ctx *ctx);
