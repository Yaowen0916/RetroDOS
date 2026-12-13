/* Stub generated-code table, used only until work/gen/modules.c exists
 * (the Makefile links this file only when work/gen/modules.c is absent).
 *
 * Interface assumed from the gen side (same contract as PEVIL's
 * work/gen/modules.c, declared in rt.h):
 *   const RtModule *const rt_modules[];        NULL-terminated
 *   const RtModule *const rt_main_module;
 *   const char *const rt_drivers[];            NULL-terminated
 *   const RtModuleFile rt_module_files[];      {0,0,0}-terminated
 *   int rt_module_interpret_only(const RtModule *module);
 * Module names must match dos.c module_for_path: mount-stripped
 * basename, parent-prefixed when it differs (RPG, FIG, DEMO, MAPA,
 * CHNA0..., GA_OPEN).  Each module's RtEntry table is {segment, offset,
 * func, print_hash, print_length} terminated by a NULL func, with
 * segment relative to the module load segment.
 *
 * With this stub every module is interpreted (cpu.c interpret_missing),
 * so the runtime skeleton can boot headless and produce EXEC/file/
 * unknown-port evidence before any recompiled code exists. */
#include "rt.h"

const RtModule *const rt_modules[] = {0};
const RtModule *const rt_main_module = 0;
const char *const rt_drivers[] = {0};
const RtModuleFile rt_module_files[] = {{0, 0, 0}};

int rt_module_interpret_only(const RtModule *module)
{
    (void)module;
    return 0;
}
