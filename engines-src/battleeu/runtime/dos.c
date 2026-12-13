/* DOS for AIR (爆笑出擊): MCB memory arena, MZ/LZEXE EXEC loader, and
 * INT 21h file/memory services over Chang's game folder.
 * Forked from pevil/runtime/dos.c; AIR differences:
 *  - Path mount: the game hard-codes absolute paths under \AIR
 *    (\AIR\RX\..., \AIR\VC\...), so the guest namespace keeps
 *    \AIR as the virtual install directory (initial cwd \AIR,
 *    AH=47h reports "AIR") while the host game_dir is the folder
 *    that *is* \AIR (default files/).  mount_strip removes the
 *    \AIR prefix at the host-mapping layer only; a path without the
 *    prefix is also accepted under game_dir (lenient alias, so both
 *    \AIR\RPG.EXE and \RPG.EXE find files/RPG.EXE).
 *  - EXEC AL=03h (load overlay, do not run) is implemented for the
 *    14 reloc=0 overlay modules; PEVIL treated it as a normal EXEC.
 * Writes never touch the original game files: created/modified files go to
 * an overlay directory (default work/save_overlay) that shadows reads;
 * overlay paths are mount-stripped too (\AIR\SAVE.DA0 lands in
 * work/save_overlay/SAVE.DA0).
 * Unknown DOS functions are logged and return CF with AX=1 (invalid
 * function), never silently faked as success. */
#include "rt.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#define mkdir(path, mode) mkdir(path)
static struct tm *localtime_r(const time_t *t, struct tm *out)
{ struct tm *r = localtime(t); if (r) *out = *r; return r; }
#endif

/* AIR is memory-hungry (Chang: 記憶體是難題): GO.EXE resizes to
 * 9216 paragraphs then allocs ~27k more; with arena at 1000h the
 * last 96-para alloc failed (largest 69) -> "NO EMS MAYBE ERR".
 * Start arena at 0800h like a lean DOS boot. */
#define ARENA_START 0x0800
#define ARENA_END 0xA000
#define MAX_HANDLES 64
#define MAX_PROCESSES 8

static char game_dir[1024];
static char overlay_dir[1024];
/* Guest-visible cwd: the game is installed at \AIR (see mount_strip). */
static char current_dir[256] = "\\BATTLEEU";
static uint16_t dta_segment, dta_offset;
static uint8_t last_exit_code;
static unsigned unknown_dos[256];

/* Guest clock (2026-12-13, sync EVILAND speed calibration):
 * DOS date/time advance with icount (25M/s, same rate as
 * PIT/VGA/audio), anchored to wall clock at first use, so
 * any CPU-speed calibration / delay loop in the game
 * measures the virtual CPU deterministically instead of
 * host speed.  BATTLEEU_WALL_CLOCK=1 restores host wall clock
 * for A/B comparison. */
#define DOS_ICOUNTS_PER_SECOND 25000000ull
static time_t dos_time_offset;
static time_t dos_base_wall;
static uint64_t dos_base_icount;
static int dos_base_set;

static time_t dos_guest_now(Cpu *c, int *hundredths)
{
    static int wall_clock = -1;
    if (wall_clock < 0)
        wall_clock = getenv("BATTLEEU_WALL_CLOCK") != NULL;
    if (wall_clock) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        if (hundredths) *hundredths = (int)(ts.tv_nsec / 10000000);
        return ts.tv_sec + dos_time_offset;
    }
    if (!dos_base_set) {
        dos_base_set = 1;
        dos_base_wall = time(NULL);
        dos_base_icount = c->icount;
    }
    uint64_t elapsed = c->icount - dos_base_icount;
    if (hundredths)
        *hundredths = (int)((elapsed % DOS_ICOUNTS_PER_SECOND) /
                            (DOS_ICOUNTS_PER_SECOND / 100));
    return dos_base_wall + (time_t)(elapsed / DOS_ICOUNTS_PER_SECOND) +
           dos_time_offset;
}

typedef struct {
    FILE *file;
    uint16_t owner;
    char dos_path[256];
    int writable;
} Handle;

static Handle handles[MAX_HANDLES];

typedef struct {
    uint16_t psp;
    uint16_t parent_psp;
    const RtModule *module;
    uint16_t load_seg;
    jmp_buf exit_jmp;
    int exit_code;
    uint16_t keep_paragraphs; /* AH=31h TSR */
    char name[64];
} Process;

static Process processes[MAX_PROCESSES];
static int process_depth = -1;

uint16_t dos_current_psp(void)
{
    return process_depth >= 0 ? processes[process_depth].psp : 0;
}

void dos_log_unknowns(void)
{
    for (int ah = 0; ah < 256; ah++) {
        if (unknown_dos[ah]) rt_log("unhandled DOS AH=%02xh x%u", ah, unknown_dos[ah]);
    }
}

/* ---- MCB arena (MCBs live in guest memory at block_segment-1) ---- */
static void mcb_write(Cpu *c, uint16_t block, int last, uint16_t owner, uint16_t paragraphs)
{
    uint32_t mcb = ((uint32_t)(block - 1)) << 4;
    c->mem[mcb] = last ? 'Z' : 'M';
    c->mem[mcb + 1] = (uint8_t)owner;
    c->mem[mcb + 2] = (uint8_t)(owner >> 8);
    c->mem[mcb + 3] = (uint8_t)paragraphs;
    c->mem[mcb + 4] = (uint8_t)(paragraphs >> 8);
}

static int mcb_read(Cpu *c, uint16_t block, uint16_t *owner, uint16_t *paragraphs)
{
    uint32_t mcb = ((uint32_t)(block - 1)) << 4;
    if (c->mem[mcb] != 'M' && c->mem[mcb] != 'Z') return 0;
    *owner = (uint16_t)(c->mem[mcb + 1] | (c->mem[mcb + 2] << 8));
    *paragraphs = (uint16_t)(c->mem[mcb + 3] | (c->mem[mcb + 4] << 8));
    return c->mem[mcb] == 'Z' ? 2 : 1;
}

static void arena_coalesce(Cpu *c)
{
    uint16_t block = ARENA_START;
    while (block < ARENA_END) {
        uint16_t owner, paragraphs;
        int kind = mcb_read(c, block, &owner, &paragraphs);
        if (!kind) break;
        uint16_t next = (uint16_t)(block + paragraphs + 1);
        if (kind == 1 && next < ARENA_END) {
            uint16_t next_owner, next_paragraphs;
            int next_kind = mcb_read(c, next, &next_owner, &next_paragraphs);
            if (next_kind && owner == 0 && next_owner == 0) {
                mcb_write(c, block, next_kind == 2, 0,
                          (uint16_t)(paragraphs + next_paragraphs + 1));
                continue;
            }
        }
        if (kind == 2) break;
        block = next;
    }
}

static uint16_t arena_largest_free(Cpu *c)
{
    uint16_t largest = 0, block = ARENA_START;
    while (block < ARENA_END) {
        uint16_t owner, paragraphs;
        int kind = mcb_read(c, block, &owner, &paragraphs);
        if (!kind) break;
        if (owner == 0 && paragraphs > largest) largest = paragraphs;
        if (kind == 2) break;
        block = (uint16_t)(block + paragraphs + 1);
    }
    return largest;
}

/* Allocate paragraphs for owner; returns block segment or 0.  When
 * take_largest is set and the largest block exceeds the request, the whole
 * block is given (DOS EXEC maxalloc behaviour). */
static uint16_t arena_alloc(Cpu *c, uint16_t paragraphs, uint16_t owner, int take_largest)
{
    uint16_t best_block = 0, best_paragraphs = 0, block = ARENA_START;
    int best_last = 0;
    while (block < ARENA_END) {
        uint16_t block_owner, block_paragraphs;
        int kind = mcb_read(c, block, &block_owner, &block_paragraphs);
        if (!kind) break;
        if (block_owner == 0 && block_paragraphs >= paragraphs &&
            (!take_largest || block_paragraphs > best_paragraphs)) {
            best_block = block;
            best_paragraphs = block_paragraphs;
            best_last = kind == 2;
            if (!take_largest) break;
        }
        if (kind == 2) break;
        block = (uint16_t)(block + block_paragraphs + 1);
    }
    if (!best_block) return 0;
    uint16_t give = take_largest ? best_paragraphs : paragraphs;
    if (best_paragraphs > give + 1) {
        mcb_write(c, best_block, 0, owner, give);
        mcb_write(c, (uint16_t)(best_block + give + 1), best_last, 0,
                  (uint16_t)(best_paragraphs - give - 1));
    } else {
        mcb_write(c, best_block, best_last, owner, best_paragraphs);
    }
    return best_block;
}

static void arena_free(Cpu *c, uint16_t block)
{
    uint16_t owner, paragraphs;
    int kind = mcb_read(c, block, &owner, &paragraphs);
    if (!kind) return;
    mcb_write(c, block, kind == 2, 0, paragraphs);
    arena_coalesce(c);
}

static int arena_resize(Cpu *c, uint16_t block, uint16_t paragraphs)
{
    uint16_t owner, old_paragraphs;
    int kind = mcb_read(c, block, &owner, &old_paragraphs);
    if (!kind) return 0;
    if (paragraphs <= old_paragraphs) {
        if (old_paragraphs > paragraphs + 1) {
            mcb_write(c, block, 0, owner, paragraphs);
            mcb_write(c, (uint16_t)(block + paragraphs + 1), kind == 2, 0,
                      (uint16_t)(old_paragraphs - paragraphs - 1));
            arena_coalesce(c);
        }
        return 1;
    }
    uint16_t next = (uint16_t)(block + old_paragraphs + 1);
    if (kind == 1 && next < ARENA_END) {
        uint16_t next_owner, next_paragraphs;
        int next_kind = mcb_read(c, next, &next_owner, &next_paragraphs);
        if (next_kind && next_owner == 0 &&
            old_paragraphs + next_paragraphs + 1 >= paragraphs) {
            uint16_t total = (uint16_t)(old_paragraphs + next_paragraphs + 1);
            if (total > paragraphs + 1) {
                mcb_write(c, block, 0, owner, paragraphs);
                mcb_write(c, (uint16_t)(block + paragraphs + 1), next_kind == 2, 0,
                          (uint16_t)(total - paragraphs - 1));
            } else {
                mcb_write(c, block, next_kind == 2, owner, total);
            }
            return 1;
        }
    }
    return 0;
}

static void arena_free_owner(Cpu *c, uint16_t owner)
{
    uint16_t block = ARENA_START;
    while (block < ARENA_END) {
        uint16_t block_owner, paragraphs;
        int kind = mcb_read(c, block, &block_owner, &paragraphs);
        if (!kind) break;
        if (block_owner == owner) mcb_write(c, block, kind == 2, 0, paragraphs);
        if (kind == 2) break;
        block = (uint16_t)(block + paragraphs + 1);
    }
    arena_coalesce(c);
}

/* ---- DOS path handling ---- */
static void read_dos_string(Cpu *c, uint16_t segment, uint16_t offset, char *out, size_t size)
{
    size_t i = 0;
    while (i + 1 < size) {
        uint8_t ch = rd8(c, segment, (uint16_t)(offset + i));
        if (!ch) break;
        out[i++] = (char)ch;
    }
    out[i] = 0;
}

/* Normalise a DOS path to uppercase, backslash separated, absolute. */
static void normalize_dos_path(const char *input, char *out, size_t size)
{
    char combined[512];
    const char *path = input;
    if (path[1] == ':') path += 2; /* drive letter */
    if (path[0] == '\\' || path[0] == '/') {
        snprintf(combined, sizeof(combined), "%s", path);
    } else {
        snprintf(combined, sizeof(combined), "%s%s%s", current_dir,
                 current_dir[strlen(current_dir) - 1] == '\\' ? "" : "\\", path);
    }
    /* Resolve . and .. components. */
    char parts[32][64];
    int count = 0;
    char copy[512];
    snprintf(copy, sizeof(copy), "%s", combined);
    for (char *token = strtok(copy, "\\/"); token; token = strtok(NULL, "\\/")) {
        if (strcmp(token, ".") == 0) continue;
        if (strcmp(token, "..") == 0) {
            if (count > 0) count--;
            continue;
        }
        if (count < 32) {
            snprintf(parts[count], sizeof(parts[count]), "%s", token);
            /* Some launchers pad module paths with spaces; trim them. */
            size_t length = strlen(parts[count]);
            while (length > 0 && parts[count][length - 1] == ' ') {
                parts[count][--length] = 0;
            }
            /* AIR templates pad the stem: "D02     .MAP" -> "D02.MAP". */
            {
                char *dot = strchr(parts[count], '.');
                if (dot) {
                    char *end = dot;
                    while (end > parts[count] && end[-1] == ' ') end--;
                    if (end != dot) memmove(end, dot, strlen(dot) + 1);
                }
            }
            /* PM1 opens extensionless files as "FRAME."; DOS treats
             * a trailing dot as no extension. */
            length = strlen(parts[count]);
            if (length > 1 && parts[count][length - 1] == '.')
                parts[count][length - 1] = 0;
            for (char *p = parts[count]; *p; p++) *p = (char)toupper((uint8_t)*p);
            count++;
        }
    }
    size_t used = 0;
    used += (size_t)snprintf(out + used, size - used, "\\");
    for (int i = 0; i < count; i++) {
        used += (size_t)snprintf(out + used, size - used, "%s%s", parts[i],
                                 i + 1 < count ? "\\" : "");
    }
}

/* Strip the virtual install prefix: \AIR -> \, \AIR\RX\X -> \RX\X.
 * Paths without the prefix pass through unchanged (lenient alias under
 * game_dir).  Input is a normalised (uppercase, absolute) DOS path;
 * the result points into the input or is the literal root. */
static const char *mount_strip(const char *dos_path)
{
    if (strcmp(dos_path, "\\BATTLEEU") == 0) return "\\";
    if (strncmp(dos_path, "\\BATTLEEU\\", 10) == 0) return dos_path + 9;
    return dos_path;
}

/* Case-insensitive host path lookup under root for a normalised DOS path. */
static int host_path(const char *root, const char *dos_path, char *out, size_t size)
{
    snprintf(out, size, "%s", root);
    char copy[512];
    snprintf(copy, sizeof(copy), "%s", mount_strip(dos_path));
    for (char *token = strtok(copy, "\\"); token; token = strtok(NULL, "\\")) {
        DIR *dir = opendir(out);
        if (!dir) return 0;
        int found = 0;
        struct dirent *entry;
        char next[1024];
        while ((entry = readdir(dir)) != NULL) {
            if (strcasecmp(entry->d_name, token) == 0) {
                snprintf(next, sizeof(next), "%s/%s", out, entry->d_name);
                found = 1;
                break;
            }
        }
        closedir(dir);
        if (!found) return 0;
        snprintf(out, size, "%s", next);
    }
    return 1;
}

static void overlay_host_path(const char *dos_path, char *out, size_t size)
{
    snprintf(out, size, "%s", overlay_dir);
    char copy[512];
    snprintf(copy, sizeof(copy), "%s", mount_strip(dos_path));
    for (char *token = strtok(copy, "\\"); token; token = strtok(NULL, "\\")) {
        size_t used = strlen(out);
        snprintf(out + used, size - used, "/%s", token);
    }
}

static void make_parent_dirs(char *path)
{
    for (char *p = path + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(path, 0777);
            *p = '/';
        }
    }
}

static int dos_file_exists(const char *dos_path)
{
    char host[1024];
    if (host_path(overlay_dir, dos_path, host, sizeof(host))) return 1;
    return host_path(game_dir, dos_path, host, sizeof(host));
}

/* BATTLEEU collision root cause (2026-12-13, Chang: 戰車穿透建築物):
 * Chang's copy has LAYMAP.INF (1000 B) entirely zero-filled and
 * LAYMAP.ADJ truncated to 2048 zero bytes (the loader seeks
 * stage*2048 and reads 2048, so 20 stages need 40960), the same
 * zero-sector damage as OPTION.MID/MUS.  SHOWTANK builds the
 * per-cell height map as ((INF[pattern] & 7) << 3) - ADJ[cell][0]
 * and blocks movement when INF[pattern] bit 3 is set or the
 * height difference is not -8/0..7/+8; with INF all zero every
 * cell is height 0 and passable, so tanks drive through houses,
 * palms and fences.  When INF is all zero, synthesise it in
 * memory from LAYMAP.PAT pattern geometry (original untouched):
 * each pattern is 36 span rows; flat ground diamonds have area
 * 360, large multi-span objects (houses/palms) area > 730 or
 * area > 600 with >= 40 spans.  Those get bit 3 (impassable),
 * mid-size terrain height 1, flat ground height 0.  This is a
 * reconstruction, not the lost original table; a nonzero INF
 * supplied later is used as-is.  ADJ is per-cell draw/height
 * adjustment; zero is the flat default, so a short/all-zero ADJ
 * is padded to 40960 zero bytes in memory.
 * BATTLEEU_NO_INF_SUB=1 disables both (reproduces penetration). */
static FILE *laymap_substitute(const char *dos_path)
{
    const char *base = strrchr(dos_path, '\\');
    base = base ? base + 1 : dos_path;
    int is_inf = strcmp(base, "LAYMAP.INF") == 0;
    int is_adj = strcmp(base, "LAYMAP.ADJ") == 0;
    if (!is_inf && !is_adj) return NULL;
    if (getenv("BATTLEEU_NO_INF_SUB")) return NULL;
    char host[1024];
    FILE *file = NULL;
    if (host_path(overlay_dir, dos_path, host, sizeof(host)))
        file = fopen(host, "rb");
    if (!file && host_path(game_dir, dos_path, host, sizeof(host)))
        file = fopen(host, "rb");
    if (!file) return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    uint8_t *data = malloc(size > 0 ? (size_t)size : 1);
    int allzero = size > 0 && data &&
        fread(data, 1, (size_t)size, file) == (size_t)size;
    if (allzero) {
        for (long i = 0; i < size; i++)
            if (data[i]) { allzero = 0; break; }
    }
    fclose(file);
    if (is_adj) {
        if (!allzero && size >= 40960) { free(data); return NULL; }
        FILE *tmp = tmpfile();
        if (!tmp) { free(data); return NULL; }
        if (!allzero && size > 0) fwrite(data, 1, (size_t)size, tmp);
        long total = allzero ? 40960 : (size < 40960 ? 40960 : size);
        for (long i = allzero ? 0 : size; i < total; i++) fputc(0, tmp);
        fseek(tmp, 0, SEEK_SET);
        rt_log("laymap sub: %s is %s (%ld bytes), padded to %ld "
               "zero-adjustment bytes in memory only",
               dos_path, allzero ? "all-zero" : "short", size, total);
        free(data);
        return tmp;
    }
    free(data);
    if (!allzero) return NULL;
    /* Synthesise INF[1000] from LAYMAP.PAT geometry. */
    uint8_t inf[1000];
    memset(inf, 0, sizeof(inf));
    FILE *pat = NULL;
    if (host_path(game_dir, "\\BATTLEEU\\LAYMAP.PAT", host, sizeof(host)))
        pat = fopen(host, "rb");
    if (!pat) return NULL;
    fseek(pat, 0, SEEK_END);
    long psize = ftell(pat);
    fseek(pat, 0, SEEK_SET);
    uint8_t *pdata = malloc(psize > 0 ? (size_t)psize : 1);
    if (!pdata || fread(pdata, 1, (size_t)psize, pat) != (size_t)psize) {
        free(pdata);
        fclose(pat);
        return NULL;
    }
    fclose(pat);
    int count = psize >= 2 ? pdata[0] | (pdata[1] << 8) : 0;
    int blocked = 0, raised = 0;
    for (int pid = 0; pid < 1000 && pid < count; pid++) {
        long off_at = 2 + (long)pid * 4;
        if (off_at + 4 > psize) break;
        uint32_t off = (uint32_t)pdata[off_at] |
                       ((uint32_t)pdata[off_at + 1] << 8) |
                       ((uint32_t)pdata[off_at + 2] << 16) |
                       ((uint32_t)pdata[off_at + 3] << 24);
        uint32_t next = off;
        if (off_at + 8 <= psize)
            next = (uint32_t)pdata[off_at + 4] |
                   ((uint32_t)pdata[off_at + 5] << 8) |
                   ((uint32_t)pdata[off_at + 6] << 16) |
                   ((uint32_t)pdata[off_at + 7] << 24);
        if (off >= (uint32_t)psize || next <= off || next > (uint32_t)psize)
            continue;
        long bp = (long)off;
        int area = 0, spans = 0, ok = 1;
        for (int row = 0; row < 36 && ok; row++) {
            while (bp < (long)next && pdata[bp] != 0) {
                if (bp + 4 > (long)next) { ok = 0; break; }
                area += (int)pdata[bp] - (int)pdata[bp + 3];
                spans++;
                bp += 4;
            }
            bp++;
        }
        if (!ok) continue;
        if (area > 730 || (area > 600 && spans >= 40)) {
            inf[pid] = 0x08; /* impassable: houses/palms/fences */
            blocked++;
        } else if (area > 430) {
            inf[pid] = 0x01; /* raised terrain, climbable */
            raised++;
        }
    }
    free(pdata);
    FILE *tmp = tmpfile();
    if (!tmp) return NULL;
    fwrite(inf, 1, sizeof(inf), tmp);
    fseek(tmp, 0, SEEK_SET);
    rt_log("laymap sub: %s is all-zero (%ld bytes), synthesised "
           "tile attributes from LAYMAP.PAT in memory only "
           "(%d impassable, %d raised of %d patterns)",
           dos_path, size, blocked, raised, count);
    return tmp;
}

/* Open a DOS file.  mode: 0 read, 1 write, 2 read/write; create truncates. */
static FILE *dos_fopen(const char *dos_path, int mode, int create)
{
    char host[1024];
    if (!create) {
        FILE *sub = laymap_substitute(dos_path);
        if (sub) return sub;
    }
    if (mode == 0 && !create) {
        FILE *file = NULL;
        if (host_path(overlay_dir, dos_path, host, sizeof(host))) file = fopen(host, "rb");
        if (!file && host_path(game_dir, dos_path, host, sizeof(host))) file = fopen(host, "rb");
        if (!file) return NULL;
        /* BATTLEEU root cause (2026-12-13): Chang's copy has
         * OPTION.MID (1790 B) and OPTION.MUS (1273 B) entirely
         * zero-filled, while TITLE/WAR1-4 .MID are valid SMF and
         * .MUS are nonzero.  SHOWTANK opens OPTION.MID, the music
         * driver reads tempo/division words as 0 and div16 by
         * zero faults before the menu (PLAN4 divide error; not
         * PKLITE, timer or the 0216h SB-probe ports).  Substitute
         * the same-format TITLE donor in memory only (full donor,
         * not truncated to the zero file's size: the driver walks
         * SMF track lengths), originals untouched.
         * BATTLEEU_NO_MUSIC_SUB=1 disables (reproduces the fault
         * path, subject to the cpu.c div0 guard). */
        const char *dot = strrchr(dos_path, '.');
        if (dot && getenv("BATTLEEU_NO_MUSIC_SUB") == NULL &&
            (strcmp(dot, ".MID") == 0 || strcmp(dot, ".MUS") == 0) &&
            strstr(dos_path, "TITLE.") == NULL) {
            fseek(file, 0, SEEK_END);
            long size = ftell(file);
            fseek(file, 0, SEEK_SET);
            uint8_t *data = malloc(size > 0 ? (size_t)size : 1);
            int allzero = size > 0 && data &&
                fread(data, 1, (size_t)size, file) == (size_t)size;
            if (allzero) {
                for (long i = 0; i < size; i++) if (data[i]) { allzero = 0; break; }
            }
            if (allzero) {
                char donor_host[1024];
                const char *donor = strcmp(dot, ".MID") == 0
                    ? "\\BATTLEEU\\TITLE.MID" : "\\BATTLEEU\\TITLE.MUS";
                FILE *df = NULL;
                if (host_path(game_dir, donor, donor_host, sizeof(donor_host)))
                    df = fopen(donor_host, "rb");
                if (df) {
                    fseek(df, 0, SEEK_END);
                    long dsize = ftell(df);
                    fseek(df, 0, SEEK_SET);
                    uint8_t *ddata = malloc(dsize > 0 ? (size_t)dsize : 1);
                    int donor_ok = ddata && dsize > 0 &&
                        fread(ddata, 1, (size_t)dsize, df) == (size_t)dsize;
                    if (donor_ok) {
                        donor_ok = 0;
                        for (long i = 0; i < dsize; i++)
                            if (ddata[i]) { donor_ok = 1; break; }
                    }
                    if (donor_ok) {
                        FILE *tmp = tmpfile();
                        if (tmp) {
                            fwrite(ddata, 1, (size_t)dsize, tmp);
                            fseek(tmp, 0, SEEK_SET);
                            rt_log("music sub: %s is all-zero (%ld bytes), donor %s (%ld bytes) in memory only",
                                   dos_path, size, donor, dsize);
                            fclose(file);
                            fclose(df);
                            free(data); free(ddata);
                            return tmp;
                        }
                    }
                    free(ddata);
                    fclose(df);
                }
            }
            free(data);
            fseek(file, 0, SEEK_SET);
        }
        return file;
    }
    overlay_host_path(dos_path, host, sizeof(host));
    make_parent_dirs(host);
    if (!create && access(host, F_OK) != 0) {
        /* Copy the original into the overlay before modifying it. */
        char original[1024];
        if (host_path(game_dir, dos_path, original, sizeof(original))) {
            FILE *in = fopen(original, "rb");
            FILE *out = fopen(host, "wb");
            if (in && out) {
                uint8_t buffer[8192];
                size_t got;
                while ((got = fread(buffer, 1, sizeof(buffer), in)) > 0) {
                    fwrite(buffer, 1, got, out);
                }
            }
            if (in) fclose(in);
            if (out) fclose(out);
        }
    }
    return fopen(host, create ? "wb+" : "rb+");
}

static int alloc_handle(FILE *file, const char *dos_path, int writable)
{
    for (int i = 5; i < MAX_HANDLES; i++) {
        if (!handles[i].file) {
            handles[i].file = file;
            handles[i].owner = dos_current_psp();
            snprintf(handles[i].dos_path, sizeof(handles[i].dos_path), "%.255s", dos_path);
            handles[i].writable = writable;
            return i;
        }
    }
    return -1;
}

static void close_owner_handles(uint16_t owner)
{
    for (int i = 5; i < MAX_HANDLES; i++) {
        if (handles[i].file && handles[i].owner == owner) {
            fclose(handles[i].file);
            handles[i].file = NULL;
        }
    }
}

/* ---- LZEXE decompression (port of tools/lzexe.py) ---- */
typedef struct {
    const uint8_t *data;
    size_t size;
    size_t pos;
    uint16_t bp;
    int bits_left;
} BitReader;

static int bit_refill(BitReader *reader)
{
    if (reader->pos + 2 > reader->size) return 0;
    reader->bp = (uint16_t)(reader->data[reader->pos] | (reader->data[reader->pos + 1] << 8));
    reader->pos += 2;
    reader->bits_left = 16;
    return 1;
}

static int bit_get(BitReader *reader)
{
    int bit = reader->bp & 1;
    if (--reader->bits_left == 0) {
        if (!bit_refill(reader)) return -1;
    } else {
        reader->bp >>= 1;
    }
    return bit;
}

static int bit_byte(BitReader *reader)
{
    if (reader->pos >= reader->size) return -1;
    return reader->data[reader->pos++];
}

static long lzexe_decompress(const uint8_t *data, size_t size, uint8_t *out, size_t capacity)
{
    BitReader reader = {data, size, 0x20, 0, 0};
    if (!bit_refill(&reader)) return -1;
    size_t produced = 0;
    for (;;) {
        int bit = bit_get(&reader);
        if (bit < 0) return -1;
        if (bit == 1) {
            int byte = bit_byte(&reader);
            if (byte < 0 || produced >= capacity) return -1;
            out[produced++] = (uint8_t)byte;
            continue;
        }
        int kind = bit_get(&reader);
        if (kind < 0) return -1;
        size_t length, distance;
        if (kind == 1) {
            int b1 = bit_byte(&reader), b2 = bit_byte(&reader);
            if (b1 < 0 || b2 < 0) return -1;
            int length_code = b2 & 7;
            distance = 8192 - (size_t)(b1 | ((b2 >> 3) << 8));
            if (length_code != 0) {
                length = (size_t)length_code + 2;
            } else {
                int al = bit_byte(&reader);
                if (al < 0) return -1;
                if (al == 0) break;
                if (al == 1) continue;
                length = (size_t)al + 1;
            }
        } else {
            int b = bit_get(&reader), cbit = bit_get(&reader);
            int al = bit_byte(&reader);
            if (b < 0 || cbit < 0 || al < 0) return -1;
            length = (size_t)(2 + b * 2 + cbit);
            distance = 256 - (size_t)al;
        }
        if (distance < 1 || distance > produced || produced + length > capacity) return -1;
        for (size_t i = 0; i < length; i++) {
            out[produced] = out[produced - distance];
            produced++;
        }
    }
    return (long)produced;
}

/* Relocation list from the LZEXE stub.  LZ91: delta stream at stub
 * offset 0x158.  LZ09 (DOR/MEO, stub disassembled 2026-12-13):
 * table at stub+0x19d, 16 groups (one per 64K chunk): u16 count,
 * then count u16 offsets; offset FFFFh means chunk_seg+1 : off-10h. */
static int lzexe_relocations(const uint8_t *data, size_t size, uint32_t *out, int capacity)
{
    if (size < 0x20) return -1;
    uint16_t stub_cs = (uint16_t)(data[0x16] | (data[0x17] << 8));
    const uint8_t *stub = data + 32 + (size_t)stub_cs * 16;
    if (memcmp(data + 0x1C, "LZ09", 4) == 0) {
        if (stub + 0x19d + 2 > data + size) return -1;
        size_t si = 0x19d;
        int count = 0;
        for (int chunk = 0; chunk < 16; chunk++) {
            if (stub + si + 2 > data + size) return -1;
            uint16_t n = (uint16_t)(stub[si] | (stub[si + 1] << 8));
            si += 2;
            for (uint16_t i = 0; i < n; i++) {
                if (stub + si + 2 > data + size) return -1;
                uint16_t off = (uint16_t)(stub[si] | (stub[si + 1] << 8));
                si += 2;
                uint32_t linear = off == 0xFFFF
                    ? (uint32_t)(chunk * 0x1000 + 1) * 16 - 0x10
                    : (uint32_t)chunk * 0x10000 + off;
                if (count < capacity) out[count] = linear;
                count++;
            }
        }
        return count;
    }
    if (stub + 0x158 >= data + size) return -1;
    size_t si = 0x158;
    uint32_t di = 0, seg = 0;
    int count = 0;
    for (;;) {
        uint8_t delta = stub[si++];
        if (delta == 0) {
            uint16_t word = (uint16_t)(stub[si] | (stub[si + 1] << 8));
            si += 2;
            if (word == 0) {
                seg += 0xFFF;
                continue;
            }
            if (word == 1) break;
            di += word;
        } else {
            di += delta;
        }
        seg += di >> 4;
        di &= 0xF;
        if (count < capacity) out[count] = seg * 16 + di;
        count++;
    }
    return count;
}

/* ---- EXEC loader ---- */
static const RtModule *module_for_path(const char *dos_path)
{
    /* Module naming assumed from the generated table (work/gen):
     * mount-stripped basename, prefixed with the parent directory when
     * it differs from the basename: \AIR\RPG.EXE -> RPG,
     * \AIR\FIG.EXE -> FIG, \AIR\GA\OPEN.EXE -> GA_OPEN.  The
     * gen side must emit exactly these names (see analysis/RUNTIME.md). */
    char copy[512];
    snprintf(copy, sizeof(copy), "%s", mount_strip(dos_path));
    char *parts[16];
    int count = 0;
    for (char *token = strtok(copy, "\\"); token && count < 16; token = strtok(NULL, "\\")) {
        parts[count++] = token;
    }
    if (!count) return NULL;
    char file[128];
    snprintf(file, sizeof(file), "%s", parts[count - 1]);
    char *dot = strrchr(file, '.');
    if (dot) *dot = 0;
    char candidate[256];
    for (char *p = file; *p; p++) if (*p == '-') *p = '_';
    if (count >= 2 && strcmp(parts[count - 2], file) != 0 &&
        strcmp(parts[count - 2], "BATTLEEU") != 0) {
        snprintf(candidate, sizeof(candidate), "%s_%s", parts[count - 2], file);
    } else {
        snprintf(candidate, sizeof(candidate), "%s", file);
    }
    for (const RtModule *const *module = rt_modules; *module; module++) {
        if (strcmp((*module)->name, candidate) == 0) return *module;
    }
    return NULL;
}

typedef struct {
    uint8_t *image;
    size_t image_size;
    uint16_t entry_cs, entry_ip, ss, sp;
    uint16_t minalloc, maxalloc;
    uint32_t relocations[8192]; /* PM2.EXE has 1099 relocs; 1024 overflowed */
    int relocation_count;
    int packed;
} LoadedImage;

static int load_executable(const char *dos_path, LoadedImage *loaded)
{
    char host[1024];
    if (!host_path(game_dir, dos_path, host, sizeof(host))) return 0;
    FILE *file = fopen(host, "rb");
    if (!file) return 0;
    fseek(file, 0, SEEK_END);
    long file_size = ftell(file);
    fseek(file, 0, SEEK_SET);
    uint8_t *data = malloc((size_t)file_size);
    if (fread(data, 1, (size_t)file_size, file) != (size_t)file_size) {
        fclose(file);
        free(data);
        return 0;
    }
    fclose(file);
    if (file_size < 32 || data[0] != 'M' || data[1] != 'Z') {
        /* .COM image: CS=DS=ES=SS=PSP, IP=100h (PM DRVKANJI.COM).
         * entry_cs/ss are relative to load_seg=PSP+10h, hence -10h. */
        memset(loaded, 0, sizeof(*loaded));
        loaded->image = data;
        loaded->image_size = (size_t)file_size;
        loaded->entry_cs = (uint16_t)-0x10;
        loaded->entry_ip = 0x100;
        loaded->ss = (uint16_t)-0x10;
        loaded->sp = 0xFFFE;
        loaded->minalloc = 0x1000;
        return 1;
    }
    memset(loaded, 0, sizeof(*loaded));
    loaded->minalloc = (uint16_t)(data[0x0A] | (data[0x0B] << 8));
    loaded->maxalloc = (uint16_t)(data[0x0C] | (data[0x0D] << 8));
    if (memcmp(data + 0x1C, "LZ91", 4) == 0 ||
        memcmp(data + 0x1C, "LZ09", 4) == 0) {
        loaded->packed = 1;
        size_t capacity = 1 << 20;
        loaded->image = malloc(capacity);
        long produced = lzexe_decompress(data, (size_t)file_size, loaded->image, capacity);
        if (produced < 0) {
            free(data);
            free(loaded->image);
            return 0;
        }
        loaded->image_size = (size_t)produced;
        uint16_t stub_cs = (uint16_t)(data[0x16] | (data[0x17] << 8));
        const uint8_t *stub = data + 32 + (size_t)stub_cs * 16;
        loaded->entry_ip = (uint16_t)(stub[0] | (stub[1] << 8));
        loaded->entry_cs = (uint16_t)(stub[2] | (stub[3] << 8));
        loaded->sp = (uint16_t)(stub[4] | (stub[5] << 8));
        loaded->ss = (uint16_t)(stub[6] | (stub[7] << 8));
        loaded->relocation_count =
            lzexe_relocations(data, (size_t)file_size, loaded->relocations, 1024);
        free(data);
        return loaded->relocation_count >= 0;
    }
    uint16_t last_page = (uint16_t)(data[2] | (data[3] << 8));
    uint16_t pages = (uint16_t)(data[4] | (data[5] << 8));
    uint16_t relocation_count = (uint16_t)(data[6] | (data[7] << 8));
    uint16_t header_paragraphs = (uint16_t)(data[8] | (data[9] << 8));
    loaded->ss = (uint16_t)(data[0x0E] | (data[0x0F] << 8));
    loaded->sp = (uint16_t)(data[0x10] | (data[0x11] << 8));
    loaded->entry_ip = (uint16_t)(data[0x14] | (data[0x15] << 8));
    loaded->entry_cs = (uint16_t)(data[0x16] | (data[0x17] << 8));
    uint16_t relocation_offset = (uint16_t)(data[0x18] | (data[0x19] << 8));
    size_t mz_size = (size_t)pages * 512 - (last_page ? 512 - last_page : 0);
    size_t header_size = (size_t)header_paragraphs * 16;
    if (mz_size > (size_t)file_size) mz_size = (size_t)file_size;
    loaded->image_size = mz_size > header_size ? mz_size - header_size : 0;
    loaded->image = malloc(loaded->image_size ? loaded->image_size : 1);
    memcpy(loaded->image, data + header_size, loaded->image_size);
    loaded->relocation_count = relocation_count > 8192 ? 8192 : relocation_count;
    for (int i = 0; i < relocation_count && i < 8192; i++) {
        uint16_t offset = (uint16_t)(data[relocation_offset + i * 4] |
                                     (data[relocation_offset + i * 4 + 1] << 8));
        uint16_t segment = (uint16_t)(data[relocation_offset + i * 4 + 2] |
                                      (data[relocation_offset + i * 4 + 3] << 8));
        loaded->relocations[i] = (uint32_t)segment * 16 + offset;
    }
    free(data);
    return 1;
}

static void write_psp(Cpu *c, uint16_t psp, uint16_t parent_psp, uint16_t block_paragraphs,
                      const char *tail)
{
    uint32_t base = (uint32_t)psp << 4;
    memset(c->mem + base, 0, 256);
    c->mem[base] = 0xCD;
    c->mem[base + 1] = 0x20; /* INT 20h */
    uint16_t top = (uint16_t)(psp + block_paragraphs);
    c->mem[base + 2] = (uint8_t)top;
    c->mem[base + 3] = (uint8_t)(top >> 8);
    c->mem[base + 0x16] = (uint8_t)parent_psp;
    c->mem[base + 0x17] = (uint8_t)(parent_psp >> 8);
    c->mem[base + 0x32] = 20; /* handle table size */
    uint16_t handle_table = 0x18;
    c->mem[base + 0x34] = (uint8_t)handle_table;
    c->mem[base + 0x35] = (uint8_t)(handle_table >> 8);
    c->mem[base + 0x36] = (uint8_t)psp;
    c->mem[base + 0x37] = (uint8_t)(psp >> 8);
    for (int i = 0; i < 20; i++) c->mem[base + 0x18 + i] = i < 5 ? (uint8_t)i : 0xFF;
    size_t tail_length = strlen(tail);
    if (tail_length > 126) tail_length = 126;
    c->mem[base + 0x80] = (uint8_t)tail_length;
    memcpy(c->mem + base + 0x81, tail, tail_length);
    c->mem[base + 0x81 + tail_length] = '\r';
}

/* Run a program; returns exit code, or -1 with *error set to a DOS error. */
static int exec_program(Cpu *c, const char *dos_path, const char *tail, int *error)
{
    LoadedImage loaded;
    if (!load_executable(dos_path, &loaded)) {
        *error = 2; /* file not found */
        return -1;
    }
    uint16_t image_paragraphs = (uint16_t)((loaded.image_size + 15) / 16);
    uint32_t needed = 0x10u + image_paragraphs + loaded.minalloc;
    uint16_t parent_psp = dos_current_psp();
    uint16_t block = arena_alloc(c, (uint16_t)needed, 0, 1);
    if (!block) {
        rt_log("EXEC %s: out of memory (need %u paragraphs, largest %u)", dos_path, needed,
               arena_largest_free(c));
        free(loaded.image);
        *error = 8;
        return -1;
    }
    uint16_t owner, block_paragraphs;
    mcb_read(c, block, &owner, &block_paragraphs);
    /* Owner is the PSP segment itself. */
    uint16_t psp = block;
    uint16_t load_seg = (uint16_t)(psp + 0x10);
    mcb_write(c, block, block + block_paragraphs + 1 >= ARENA_END, psp, block_paragraphs);
    write_psp(c, psp, parent_psp ? parent_psp : psp, block_paragraphs, tail);
    /* DOS does not clear the allocated block beyond the image: the
     * parent's stack may physically lie inside the child's block, and
     * clearing it would destroy the EXEC return address (PEVIL lesson). */
    memset(c->mem + ((uint32_t)load_seg << 4), 0, (size_t)image_paragraphs * 16);
    memcpy(c->mem + ((uint32_t)load_seg << 4), loaded.image, loaded.image_size);
    for (int i = 0; i < loaded.relocation_count; i++) {
        uint32_t linear = ((uint32_t)load_seg << 4) + loaded.relocations[i];
        uint16_t value = (uint16_t)(c->mem[linear] | (c->mem[linear + 1] << 8));
        value = (uint16_t)(value + load_seg);
        c->mem[linear] = (uint8_t)value;
        c->mem[linear + 1] = (uint8_t)(value >> 8);
    }
    const RtModule *module = module_for_path(dos_path);
    rt_log("EXEC %s%s: PSP %04xh load %04xh entry %04x:%04xh image %zu bytes relocs %d module %s",
           dos_path, loaded.packed ? " (LZEXE)" : "", psp, load_seg,
           (uint16_t)(load_seg + loaded.entry_cs), loaded.entry_ip, loaded.image_size,
           loaded.relocation_count, module ? module->name : "(interpreted)");
    if (module) {
        rt_register_instance(module, load_seg, (uint16_t)(block_paragraphs - 0x10));
    }
    if (process_depth + 1 >= MAX_PROCESSES) {
        free(loaded.image);
        *error = 8;
        return -1;
    }
    /* Save parent CPU state. */
    Cpu saved = *c;
    if (getenv("BATTLEEU_DEBUG_EXEC"))
        rt_log("EXEC save parent cs %04x ss:sp %04x:%04x ret %04x stacktop %04x",
               saved.cs, saved.ss, saved.sp, saved.ret_ip,
               rd16(c, saved.ss, saved.sp));
    process_depth++;
    Process *process = &processes[process_depth];
    process->psp = psp;
    process->parent_psp = parent_psp;
    process->module = module;
    process->load_seg = load_seg;
    process->exit_code = 0;
    snprintf(process->name, sizeof(process->name), "%s", dos_path);
    dta_segment = psp;
    dta_offset = 0x80;

    c->ax.x = 0;
    c->bx.x = (uint16_t)loaded.image_size;
    c->cx.x = (uint16_t)(loaded.image_size >> 16);
    c->dx.x = 0;
    c->si = c->di = c->bp = 0;
    c->ds = c->es = psp;
    c->ss = (uint16_t)(load_seg + loaded.ss);
    c->sp = loaded.sp;
    c->cs = (uint16_t)(load_seg + loaded.entry_cs);
    c->flags = F_IF | 0x0002;
    c->module = module;
    c->load_seg = load_seg;
    free(loaded.image);

    {
        /* Trampoline for guest IRQ-handler longjmps (see cpu.c):
         * resume at the handler's saved continuation with a fresh
         * C stack, following far-return chains. */
        jmp_buf saved_longjmp;
        int saved_armed = rt_irq_longjmp_armed;
        memcpy(saved_longjmp, rt_irq_longjmp_jmp, sizeof(jmp_buf));
        uint16_t resume_cs = c->cs, resume_ip = loaded.entry_ip;
        int first = 1;
        if (setjmp(process->exit_jmp) == 0) {
            for (;;) {
                rt_irq_longjmp_armed = 1;
                if (setjmp(rt_irq_longjmp_jmp) != 0) {
                    resume_cs = rt_irq_longjmp_cs;
                    resume_ip = rt_irq_longjmp_ip;
                    first = 0;
                    continue;
                }
                if (first) {
                    first = 0;
                    rt_start(c, resume_cs, resume_ip);
                } else {
                    c->ret_cs = 0;
                    c->ret_ip = 0;
                    rt_call_far(c, resume_cs, resume_ip);
                }
                if ((c->ret_cs || c->ret_ip) && c->ret_ip != 0xFFFE) {
                    resume_cs = c->ret_cs;
                    resume_ip = c->ret_ip;
                    continue;
                }
                break;
            }
            rt_log("%s returned without DOS exit", dos_path);
            process->exit_code = 0;
        }
        memcpy(rt_irq_longjmp_jmp, saved_longjmp, sizeof(jmp_buf));
        rt_irq_longjmp_armed = saved_armed;
    }
    int exit_code = process->exit_code;
    rt_log("EXIT %s code %d", dos_path, exit_code);
    close_owner_handles(psp);
    if (module) rt_unregister_instance(load_seg);
    if (process->keep_paragraphs) {
        /* Shrink PSP block to kept size; remainder becomes free so the
         * next EXEC does not overwrite resident handlers (PM HANDRV /
         * MUSDRV).  Other blocks owned by the TSR are freed. */
        uint16_t keep = process->keep_paragraphs;
        uint16_t owner, paras; int kind = mcb_read(c, psp, &owner, &paras);
        if (kind && keep < paras) {
            mcb_write(c, psp, 0, psp, keep);
            mcb_write(c, (uint16_t)(psp + keep + 1), kind == 2, 0,
                      (uint16_t)(paras - keep - 1));
            arena_coalesce(c);
        }
        /* free non-PSP blocks of this owner */
        uint16_t blk = ARENA_START;
        while (blk < ARENA_END) {
            uint16_t o, pp; int k = mcb_read(c, blk, &o, &pp);
            if (!k) break;
            if (o == psp && blk != psp) mcb_write(c, blk, k == 2, 0, pp);
            if (k == 2) break;
            blk = (uint16_t)(blk + pp + 1);
        }
        arena_coalesce(c);
    } else {
        arena_free_owner(c, psp);
    }
    process_depth--;
    last_exit_code = (uint8_t)exit_code;
    /* Restore parent registers/segments/module (memory and icount stay). */
    uint64_t icount = c->icount;
    uint8_t *mem = c->mem;
    *c = saved;
    if (getenv("BATTLEEU_DEBUG_EXEC"))
        rt_log("EXEC restore parent cs %04x ss:sp %04x:%04x ret %04x stacktop %04x",
               c->cs, c->ss, c->sp, c->ret_ip, rd16(c, c->ss, c->sp));
    c->icount = icount;
    c->mem = mem;
    if (process_depth >= 0) {
        dta_segment = processes[process_depth].psp;
        dta_offset = 0x80;
    }
    return exit_code;
}

/* EXEC AL=03h: load an overlay image at the caller-supplied segment
 * (parameter block ES:BX: load segment, relocation factor) without
 * creating a PSP or running it.  AIR's 14 overlay modules (CHNA0-6,
 * DATE2, ITEM/ITEM2, MAP0, MAPA, MON, ORC) have reloc=0 and SS:SP=0,
 * so the caller far-calls into the loaded image itself; registering
 * the instance here is what lets rt_call_far dispatch to the
 * recompiled overlay (or interpret it) instead of reporting "no
 * registered module there".  Returns 0 or a DOS error code.
 * Unknown until boot tracing: whether AIR uses AL=03h at all, or
 * reads overlays with plain file I/O into its own buffer (in which
 * case this path never fires and far calls into the buffer fall back
 * to the interpreter -- see analysis/RUNTIME.md). */
static int load_overlay(Cpu *c, const char *dos_path, uint16_t param_segment,
                        uint16_t param_offset)
{
    uint16_t load_seg = rd16(c, param_segment, param_offset);
    uint16_t reloc_factor = rd16(c, param_segment, (uint16_t)(param_offset + 2));
    LoadedImage loaded;
    if (!load_executable(dos_path, &loaded)) return 2; /* file not found */
    if (!reloc_factor) reloc_factor = load_seg;
    uint32_t base = (uint32_t)load_seg << 4;
    if (base + loaded.image_size > 0xA0000) {
        rt_log("EXEC overlay %s: load segment %04xh + %zu bytes exceeds arena",
               dos_path, load_seg, loaded.image_size);
        free(loaded.image);
        return 8;
    }
    memcpy(c->mem + base, loaded.image, loaded.image_size);
    for (int i = 0; i < loaded.relocation_count; i++) {
        uint32_t linear = base + loaded.relocations[i];
        uint16_t value = (uint16_t)(c->mem[linear] | (c->mem[linear + 1] << 8));
        value = (uint16_t)(value + reloc_factor);
        c->mem[linear] = (uint8_t)value;
        c->mem[linear + 1] = (uint8_t)(value >> 8);
    }
    const RtModule *module = module_for_path(dos_path);
    uint16_t paragraphs = (uint16_t)((loaded.image_size + 15) / 16 + loaded.minalloc);
    rt_log("EXEC overlay %s%s: load %04xh reloc-factor %04xh image %zu bytes relocs %d module %s",
           dos_path, loaded.packed ? " (LZEXE)" : "", load_seg, reloc_factor,
           loaded.image_size, loaded.relocation_count,
           module ? module->name : "(interpreted)");
    if (module) rt_register_instance(module, load_seg, paragraphs);
    free(loaded.image);
    return 0;
}

static void dos_exit_process(Cpu *c, int code)
{
    (void)c;
    if (process_depth < 0) exit(code);
    processes[process_depth].exit_code = code;
    longjmp(processes[process_depth].exit_jmp, 1);
}

int dos_run(Cpu *c, const char *name, const char *tail)
{
    char dos_path[512];
    normalize_dos_path(name, dos_path, sizeof(dos_path));
    int error = 0;
    int code = exec_program(c, dos_path, tail, &error);
    if (code < 0) {
        rt_log("cannot run %s: DOS error %d", dos_path, error);
        return 1;
    }
    return code;
}

void dos_init(Cpu *c, const char *game, const char *overlay)
{
    snprintf(game_dir, sizeof(game_dir), "%s", game);
    snprintf(overlay_dir, sizeof(overlay_dir), "%s", overlay);
    mkdir(overlay_dir, 0777);
    { const char *code = getenv("BATTLEEU_CODE"); snprintf(current_dir, sizeof(current_dir), "\\%s", code && code[0] ? code : "BATTLEEU"); }
    mcb_write(c, ARENA_START, 1, 0, (uint16_t)(ARENA_END - ARENA_START - 1));
    dta_segment = 0;
    dta_offset = 0x80;
    rt_log("DOS: game dir %s mounted at %s (cwd %s), overlay %s, arena %04xh-%04xh",
           game_dir, current_dir, current_dir, overlay_dir, ARENA_START, ARENA_END);
}

/* ---- INT 21h ---- */
static void set_error(Cpu *c, uint16_t code)
{
    c->flags |= F_CF;
    c->ax.x = code;
}

static void set_success(Cpu *c)
{
    c->flags &= ~F_CF;
}

static int wildcard_match(const char *pattern, const char *name)
{
    while (*pattern) {
        if (*pattern == '*') {
            pattern++;
            if (!*pattern) return 1;
            for (const char *p = name; *p; p++) {
                if (wildcard_match(pattern, p)) return 1;
            }
            return 0;
        }
        if (*pattern != '?' && toupper((uint8_t)*pattern) != toupper((uint8_t)*name)) return 0;
        pattern++;
        name++;
    }
    return *name == 0;
}

typedef struct {
    char dos_dir[512];
    char pattern[64];
    int index;
    int active;
} FindState;

static FindState find_state;

static int find_next(Cpu *c)
{
    /* Collect matching names from overlay then game dir (deduplicated). */
    char names[256][64];
    int count = 0;
    const char *roots[2] = {overlay_dir, game_dir};
    for (int root = 0; root < 2; root++) {
        char host[1024];
        if (!host_path(roots[root], find_state.dos_dir, host, sizeof(host))) continue;
        DIR *dir = opendir(host);
        if (!dir) continue;
        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL) {
            if (entry->d_name[0] == '.') continue;
            char upper[64];
            snprintf(upper, sizeof(upper), "%.63s", entry->d_name);
            for (char *p = upper; *p; p++) *p = (char)toupper((uint8_t)*p);
            if (!wildcard_match(find_state.pattern, upper)) continue;
            int duplicate = 0;
            for (int i = 0; i < count; i++) duplicate |= strcmp(names[i], upper) == 0;
            if (!duplicate && count < 256) {
                snprintf(names[count++], sizeof(names[0]), "%s", upper);
            }
        }
        closedir(dir);
    }
    if (find_state.index >= count) return 0;
    const char *name = names[find_state.index++];
    uint32_t dta = ((uint32_t)dta_segment << 4) + dta_offset;
    memset(c->mem + dta, 0, 43);
    char dos_path[512];
    snprintf(dos_path, sizeof(dos_path), "%.400s\\%.100s", find_state.dos_dir, name);
    char host[1024];
    struct stat st;
    long size = 0;
    if (host_path(overlay_dir, dos_path, host, sizeof(host)) && stat(host, &st) == 0) {
        size = (long)st.st_size;
    } else if (host_path(game_dir, dos_path, host, sizeof(host)) && stat(host, &st) == 0) {
        size = (long)st.st_size;
    }
    c->mem[dta + 21] = 0x20; /* archive */
    c->mem[dta + 26] = (uint8_t)size;
    c->mem[dta + 27] = (uint8_t)(size >> 8);
    c->mem[dta + 28] = (uint8_t)(size >> 16);
    c->mem[dta + 29] = (uint8_t)(size >> 24);
    size_t name_length = strlen(name);
    if (name_length > 12) name_length = 12;
    memcpy(c->mem + dta + 30, name, name_length);
    return 1;
}

int dos_int21(Cpu *c)
{
    uint8_t ah = c->ax.b.h;
    char path[512], dos_path[512];
    switch (ah) {
    case 0x00:
        dos_exit_process(c, 0);
        return 1;
    case 0x31: /* terminate and stay resident: DX=paragraphs to keep */
        if (process_depth >= 0) processes[process_depth].keep_paragraphs = c->dx.x;
        rt_log("TSR keep %u paragraphs (exit %u)", c->dx.x, c->ax.b.l);
        dos_exit_process(c, c->ax.b.l);
        return 1;
    case 0x01: case 0x07: case 0x08: { /* read char (blocking via BIOS queue) */
        Cpu saved = *c;
        c->ax.x = 0x0000;
        machine_bios_int(c, 0x16);
        uint8_t ch = c->ax.b.l;
        c->ax.x = saved.ax.x;
        c->ax.b.l = ch;
        if (ah == 0x01) fputc(ch, stdout);
        return 1;
    }
    case 0x02:
        fputc(c->dx.b.l, stdout);
        fflush(stdout);
        c->ax.b.l = c->dx.b.l;
        return 1;
    case 0x06:
        if (c->dx.b.l == 0xFF) {
            Cpu saved = *c;
            c->ax.x = 0x0100;
            machine_bios_int(c, 0x16);
            if (c->flags & F_ZF) {
                c->ax.x = saved.ax.x;
                c->flags |= F_ZF;
            } else {
                uint8_t ch = c->ax.b.l;
                c->ax.x = saved.ax.x;
                c->ax.b.l = ch;
                c->flags &= ~F_ZF;
            }
        } else {
            fputc(c->dx.b.l, stdout);
            fflush(stdout);
        }
        return 1;
    case 0x09: { /* print $-terminated string */
        uint16_t offset = c->dx.x;
        for (int i = 0; i < 4096; i++) {
            uint8_t ch = rd8(c, c->ds, (uint16_t)(offset + i));
            if (ch == '$') break;
            fputc(ch, stdout);
        }
        fflush(stdout);
        c->ax.b.l = '$';
        return 1;
    }
    case 0x0B: { /* check stdin status */
        Cpu saved = *c;
        c->ax.x = 0x0100;
        machine_bios_int(c, 0x16);
        int ready = !(c->flags & F_ZF);
        c->ax.x = saved.ax.x;
        c->ax.b.l = ready ? 0xFF : 0x00;
        return 1;
    }
    case 0x0C: /* flush keyboard buffer, then optional input function */
        if (c->ax.b.l == 0x01 || c->ax.b.l == 0x06 || c->ax.b.l == 0x07 ||
            c->ax.b.l == 0x08 || c->ax.b.l == 0x0A) {
            uint8_t sub = c->ax.b.l;
            c->ax.b.h = sub;
            return dos_int21(c);
        }
        return 1;
    case 0x0E: /* select drive */
        c->ax.b.l = 3;
        return 1;
    case 0x19:
        c->ax.b.l = 2; /* C: */
        return 1;
    case 0x1A:
        dta_segment = c->ds;
        dta_offset = c->dx.x;
        return 1;
    case 0x25: { /* set interrupt vector */
        uint8_t number = c->ax.b.l;
        wr16(c, 0, (uint16_t)(number * 4), c->dx.x);
        wr16(c, 0, (uint16_t)(number * 4 + 2), c->ds);
        return 1;
    }
    case 0x2A: {
        time_t now = dos_guest_now(c, NULL);
        struct tm *local = localtime(&now);
        c->cx.x = (uint16_t)(local->tm_year + 1900);
        c->dx.b.h = (uint8_t)(local->tm_mon + 1);
        c->dx.b.l = (uint8_t)local->tm_mday;
        c->ax.b.l = (uint8_t)local->tm_wday;
        return 1;
    }
    case 0x2C: { /* get time; guest clock, see dos_guest_now */
        /* Idle fast-forward (AIR/SS delay loop, 2026-12-13): SS
         * busy-polls AH=2C waiting for DH (seconds) to change;
         * at 8 icounts/iteration and 25M icounts/guest-second
         * that is 3.1M host INT 21h calls per guest second.
         * When calls come back-to-back (tight poll, same tick),
         * advance guest time to the next hundredth boundary --
         * the result the poller is waiting for -- and run the
         * event check so timer IRQs/frames still deliver.
         * BATTLEEU_NO_TIME_FF=1 disables. */
        static uint64_t last_poll_icount;
        static int ff_enabled = -1;
        if (ff_enabled < 0) ff_enabled = getenv("BATTLEEU_NO_TIME_FF") == NULL;
        if (ff_enabled && last_poll_icount &&
            c->icount - last_poll_icount < 4096) {
            uint64_t tick = DOS_ICOUNTS_PER_SECOND / 100;
            uint64_t next = (c->icount / tick + 1) * tick;
            if (next > c->icount) {
                c->icount = next;
                rt_poll_events(c);
            }
        }
        last_poll_icount = c->icount;
        int hundredths = 0;
        time_t now = dos_guest_now(c, &hundredths);
        struct tm *local = localtime(&now);
        c->cx.b.h = (uint8_t)local->tm_hour;
        c->cx.b.l = (uint8_t)local->tm_min;
        c->dx.b.h = (uint8_t)local->tm_sec;
        c->dx.b.l = (uint8_t)hundredths;
        return 1;
    }
    case 0x2B: { /* set date; AL=0 ok, FF bad */
        struct tm tmv;
        time_t now = dos_guest_now(c, NULL);
        localtime_r(&now, &tmv);
        tmv.tm_year = c->cx.x - 1900;
        tmv.tm_mon = c->dx.b.h - 1;
        tmv.tm_mday = c->dx.b.l;
        time_t want = mktime(&tmv);
        if (want == (time_t)-1) { c->ax.b.l = 0xFF; return 1; }
        dos_time_offset += want - now;
        c->ax.b.l = 0;
        return 1;
    }
    case 0x2D: { /* set time; AL=0 ok, FF bad */
        if (c->cx.b.h > 23 || c->cx.b.l > 59 || c->dx.b.h > 59) {
            c->ax.b.l = 0xFF;
            return 1;
        }
        struct tm tmv;
        time_t now = dos_guest_now(c, NULL);
        localtime_r(&now, &tmv);
        tmv.tm_hour = c->cx.b.h;
        tmv.tm_min = c->cx.b.l;
        tmv.tm_sec = c->dx.b.h;
        dos_time_offset += mktime(&tmv) - now;
        c->ax.b.l = 0;
        return 1;
    }
    case 0x2F:
        c->es = dta_segment;
        c->bx.x = dta_offset;
        return 1;
    case 0x30:
        c->ax.x = 0x0700; /* DOS 7.0 */
        c->bx.x = 0;
        c->cx.x = 0;
        return 1;
    case 0x35: { /* get interrupt vector */
        uint8_t number = c->ax.b.l;
        c->bx.x = rd16(c, 0, (uint16_t)(number * 4));
        c->es = rd16(c, 0, (uint16_t)(number * 4 + 2));
        return 1;
    }
    case 0x36: /* disk free space */
        c->ax.x = 8;
        c->bx.x = 0xFFFF;
        c->cx.x = 512;
        c->dx.x = 0xFFFF;
        return 1;
    case 0x39: /* mkdir (overlay) */
    case 0x3A: { /* rmdir (overlay) */
        read_dos_string(c, c->ds, c->dx.x, path, sizeof(path));
        normalize_dos_path(path, dos_path, sizeof(dos_path));
        char host[1024];
        overlay_host_path(dos_path, host, sizeof(host));
        make_parent_dirs(host);
        int result = ah == 0x39 ? mkdir(host, 0777) : rmdir(host);
        if (result == 0) set_success(c);
        else set_error(c, 5);
        return 1;
    }
    case 0x3B: { /* chdir */
        read_dos_string(c, c->ds, c->dx.x, path, sizeof(path));
        normalize_dos_path(path, dos_path, sizeof(dos_path));
        char host[1024];
        if (strcmp(dos_path, "\\") == 0 || strcmp(dos_path, "\\BATTLEEU") == 0 ||
            host_path(game_dir, dos_path, host, sizeof(host)) ||
            host_path(overlay_dir, dos_path, host, sizeof(host))) {
            snprintf(current_dir, sizeof(current_dir), "%.255s", dos_path);
            set_success(c);
        } else {
            set_error(c, 3);
        }
        return 1;
    }
    case 0x3C: case 0x3D: { /* create / open */
        read_dos_string(c, c->ds, c->dx.x, path, sizeof(path));
        normalize_dos_path(path, dos_path, sizeof(dos_path));
        int mode = ah == 0x3C ? 2 : (c->ax.b.l & 3);
        FILE *file = dos_fopen(dos_path, mode, ah == 0x3C);
        if (!file) {
            rt_log("open %s mode %d: not found", dos_path, mode);
            set_error(c, 2);
            return 1;
        }
        int handle = alloc_handle(file, dos_path, mode != 0);
        if (handle < 0) {
            fclose(file);
            set_error(c, 4);
            return 1;
        }
        rt_log("open %s mode %d -> handle %d", dos_path, mode, handle);
        c->ax.x = (uint16_t)handle;
        set_success(c);
        return 1;
    }
    case 0x3E: {
        int handle = c->bx.x;
        if (handle >= 5 && handle < MAX_HANDLES && handles[handle].file) {
            fclose(handles[handle].file);
            handles[handle].file = NULL;
            set_success(c);
        } else if (handle < 5) {
            set_success(c);
        } else {
            set_error(c, 6);
        }
        return 1;
    }
    case 0x3F: case 0x40: { /* read / write */
        int handle = c->bx.x;
        if (handle < 5) {
            if (ah == 0x40) {
                for (int i = 0; i < c->cx.x; i++) {
                    fputc(rd8(c, c->ds, (uint16_t)(c->dx.x + i)), stdout);
                }
                fflush(stdout);
                c->ax.x = c->cx.x;
                set_success(c);
            } else {
                set_error(c, 6);
            }
            return 1;
        }
        if (handle >= MAX_HANDLES || !handles[handle].file) {
            set_error(c, 6);
            return 1;
        }
        FILE *file = handles[handle].file;
        uint32_t address = ((uint32_t)c->ds << 4) + c->dx.x;
        if (getenv("BATTLEEU_DEBUG_IO"))
            rt_log("DOS %s handle %d %s dest %04x:%04x linear %05x count %u cs %04x",
                   ah == 0x3F ? "read" : "write", handle, handles[handle].dos_path,
                   c->ds, c->dx.x, address, c->cx.x, c->cs);
        size_t done;
        if (ah == 0x3F) {
            /* VGA aperture reads must go through MMIO. */
            if (address >= 0xA0000 && address < 0xB0000) {
                uint8_t buffer[65536];
                done = fread(buffer, 1, c->cx.x, file);
                for (size_t i = 0; i < done; i++) {
                    machine_mmio_write8(c, address + (uint32_t)i, buffer[i]);
                }
            } else if (address >= 0xE0000 && address < 0xF0000) {
                uint8_t buffer[65536];
                done = fread(buffer, 1, c->cx.x, file);
                for (size_t i = 0; i < done; i++) ems_write8(address + (uint32_t)i, buffer[i]);
            } else {
                done = fread(c->mem + (address & 0xFFFFF), 1, c->cx.x, file);
            }
        } else {
            if (address >= 0xA0000 && address < 0xB0000) {
                uint8_t buffer[65536];
                for (int i = 0; i < c->cx.x; i++) {
                    buffer[i] = machine_mmio_read8(c, address + (uint32_t)i);
                }
                done = fwrite(buffer, 1, c->cx.x, file);
            } else if (address >= 0xE0000 && address < 0xF0000) {
                uint8_t buffer[65536];
                for (int i = 0; i < c->cx.x; i++) buffer[i] = ems_read8(address + (uint32_t)i);
                done = fwrite(buffer, 1, c->cx.x, file);
            } else {
                done = fwrite(c->mem + (address & 0xFFFFF), 1, c->cx.x, file);
            }
            fflush(file);
        }
        c->ax.x = (uint16_t)done;
        set_success(c);
        return 1;
    }
    case 0x41: { /* delete (overlay only) */
        read_dos_string(c, c->ds, c->dx.x, path, sizeof(path));
        normalize_dos_path(path, dos_path, sizeof(dos_path));
        char host[1024];
        overlay_host_path(dos_path, host, sizeof(host));
        if (unlink(host) == 0) set_success(c);
        else set_error(c, 2);
        return 1;
    }
    case 0x42: { /* seek */
        int handle = c->bx.x;
        if (handle >= MAX_HANDLES || !handles[handle].file) {
            set_error(c, 6);
            return 1;
        }
        long offset = (long)(int32_t)(((uint32_t)c->cx.x << 16) | c->dx.x); /* PM2 seeks -6 from EOF for LBX trailer */
        int whence = c->ax.b.l == 0 ? SEEK_SET : c->ax.b.l == 1 ? SEEK_CUR : SEEK_END;
        if (fseek(handles[handle].file, offset, whence) != 0) {
            set_error(c, 25);
            return 1;
        }
        long position = ftell(handles[handle].file);
        if (getenv("BATTLEEU_DEBUG_IO")) rt_log("DOS seek handle %d %s whence %d offset %ld -> %ld", handle, handles[handle].dos_path, whence, offset, position);
        c->ax.x = (uint16_t)position;
        c->dx.x = (uint16_t)(position >> 16);
        set_success(c);
        return 1;
    }
    case 0x43: /* file attributes */
        read_dos_string(c, c->ds, c->dx.x, path, sizeof(path));
        normalize_dos_path(path, dos_path, sizeof(dos_path));
        if (dos_file_exists(dos_path)) {
            c->cx.x = 0x20;
            set_success(c);
        } else {
            set_error(c, 2);
        }
        return 1;
    case 0x44: /* IOCTL: report character device for std handles, file else */
        if (c->ax.b.l == 0x00) {
            c->dx.x = c->bx.x < 5 ? 0x80D3 : 0x0040;
            set_success(c);
        } else {
            set_error(c, 1);
        }
        return 1;
    case 0x47: { /* get current directory */
        const char *dir = current_dir[0] == '\\' ? current_dir + 1 : current_dir;
        size_t i = 0;
        while (dir[i]) {
            wr8(c, c->ds, (uint16_t)(c->si + i), (uint8_t)dir[i]);
            i++;
        }
        wr8(c, c->ds, (uint16_t)(c->si + i), 0);
        c->ax.x = 0x0100;
        set_success(c);
        return 1;
    }
    case 0x48: { /* allocate memory */
        uint16_t want = c->bx.x;
        uint16_t block = arena_alloc(c, c->bx.x, dos_current_psp(), 0);
        if (getenv("BATTLEEU_DEBUG_IO")) rt_log("DOS alloc %u para -> %04xh (largest %u)", want, block, arena_largest_free(c));
        if (!block) {
            c->bx.x = arena_largest_free(c);
            set_error(c, 8);
            return 1;
        }
        c->ax.x = block;
        set_success(c);
        return 1;
    }
    case 0x49: /* free memory (ES = block) */
        if (getenv("BATTLEEU_DEBUG_IO")) rt_log("DOS free %04xh", c->es);
        arena_free(c, c->es);
        set_success(c);
        return 1;
    case 0x4A: /* resize memory block (ES = block, BX = paragraphs) */
        if (getenv("BATTLEEU_DEBUG_IO")) rt_log("DOS resize %04xh to %u para", c->es, c->bx.x);
        if (arena_resize(c, c->es, c->bx.x)) {
            if (process_depth >= 0 && c->es == processes[process_depth].psp &&
                processes[process_depth].module) {
                rt_resize_instance(processes[process_depth].load_seg,
                                   c->bx.x > 0x10 ? (uint16_t)(c->bx.x - 0x10) : 0);
            }
            set_success(c);
        } else {
            uint16_t owner, paragraphs;
            mcb_read(c, c->es, &owner, &paragraphs);
            c->bx.x = paragraphs;
            set_error(c, 8);
        }
        return 1;
    case 0x4B: { /* EXEC */
        if (c->ax.b.l == 0x03) { /* load overlay, do not run */
            read_dos_string(c, c->ds, c->dx.x, path, sizeof(path));
            normalize_dos_path(path, dos_path, sizeof(dos_path));
            int overlay_error = load_overlay(c, dos_path, c->es, c->bx.x);
            if (overlay_error) set_error(c, (uint16_t)overlay_error);
            else {
                c->ax.x = 0;
                set_success(c);
            }
            return 1;
        }
        if (c->ax.b.l != 0x00) {
            /* AL=01h (load, do not execute) is not implemented; log it
             * rather than silently running the program (PEVIL ran it). */
            rt_log("EXEC AL=%02xh not implemented", c->ax.b.l);
            set_error(c, 1);
            return 1;
        }
        read_dos_string(c, c->ds, c->dx.x, path, sizeof(path));
        normalize_dos_path(path, dos_path, sizeof(dos_path));
        char tail[128] = "";
        uint16_t param_segment = c->es, param_offset = c->bx.x;
        uint16_t tail_offset = rd16(c, param_segment, (uint16_t)(param_offset + 2));
        uint16_t tail_segment = rd16(c, param_segment, (uint16_t)(param_offset + 4));
        if (tail_segment || tail_offset) {
            uint8_t length = rd8(c, tail_segment, tail_offset);
            if (length > 126) length = 126;
            for (int i = 0; i < length; i++) {
                tail[i] = (char)rd8(c, tail_segment, (uint16_t)(tail_offset + 1 + i));
            }
            tail[length] = 0;
            while (length > 0 && (tail[length - 1] == '\r' || tail[length - 1] == ' ')) {
                tail[--length] = 0;
            }
        }
        int error = 0;
        int code = exec_program(c, dos_path, tail, &error);
        rt_log("EXEC %s returned code %d error %d CF=%d state61=%04x:%04x", dos_path, code,
               error, !!(c->flags & F_CF), rd16(c, 0, 0x61 * 4 + 2), rd16(c, 0, 0x61 * 4));
        rt_log("vectors 08=%04x:%04x 09=%04x:%04x pic_mask=%02x IF=%d",
               rd16(c, 0, 0x08 * 4 + 2), rd16(c, 0, 0x08 * 4),
               rd16(c, 0, 0x09 * 4 + 2), rd16(c, 0, 0x09 * 4),
               machine_pic_mask(), !!(c->flags & F_IF));
        if (code < 0) {
            set_error(c, (uint16_t)error);
        } else {
            c->ax.x = 0;
            set_success(c);
        }
        return 1;
    }
    case 0x4C:
        dos_exit_process(c, c->ax.b.l);
        return 1;
    case 0x4D:
        c->ax.x = last_exit_code;
        set_success(c);
        return 1;
    case 0x4E: { /* find first */
        read_dos_string(c, c->ds, c->dx.x, path, sizeof(path));
        normalize_dos_path(path, dos_path, sizeof(dos_path));
        char *slash = strrchr(dos_path, '\\');
        if (slash && slash != dos_path) {
            snprintf(find_state.pattern, sizeof(find_state.pattern), "%.63s", slash + 1);
            *slash = 0;
            snprintf(find_state.dos_dir, sizeof(find_state.dos_dir), "%s", dos_path);
        } else {
            snprintf(find_state.pattern, sizeof(find_state.pattern), "%.63s",
                     slash ? slash + 1 : dos_path);
            snprintf(find_state.dos_dir, sizeof(find_state.dos_dir), "\\");
        }
        find_state.index = 0;
        find_state.active = 1;
        if (find_next(c)) set_success(c);
        else set_error(c, 18);
        return 1;
    }
    case 0x4F:
        if (find_state.active && find_next(c)) set_success(c);
        else set_error(c, 18);
        return 1;
    case 0x57: /* file date/time */
        if (c->ax.b.l == 0x00) {
            c->cx.x = 0;
            c->dx.x = 0x2100;
            set_success(c);
        } else {
            set_success(c);
        }
        return 1;
    case 0x62:
        c->bx.x = dos_current_psp();
        set_success(c);
        return 1;
    default:
        if (unknown_dos[ah]++ == 0) {
            rt_log("unhandled DOS AH=%02xh AX=%04xh BX=%04xh CX=%04xh DX=%04xh", ah, c->ax.x,
                   c->bx.x, c->cx.x, c->dx.x);
        }
        set_error(c, 1);
        return 1;
    }
}

/* ---- INT dispatch ---- */
void rt_int(Cpu *c, uint8_t number)
{
    rt_changes++;
    switch (number) {
    case 0x20:
        dos_exit_process(c, 0);
        return;
    case 0x21:
        dos_int21(c);
        return;
    case 0x27: /* terminate and stay resident: treat as exit */
        dos_exit_process(c, 0);
        return;
    case 0x67:
        ems_int67(c);
        return;
    case 0x15:
        /* PM1 HANDRV installs its kanji-font handler directly in the
         * IVT (INT 15h AX=5000h returns ES:BX glyph routine); a guest
         * vector must win over the BIOS stub, else CF stays clear and
         * the game far-calls the unchanged ES:BX into its data. */
        if (c->ax.x == 0x5000) {
            /* ETen kanji font query: no font driver resident in
             * this runtime yet; CF=1 makes the game skip the glyph
             * (blank Chinese) instead of far-calling unchanged
             * ES:BX.  HANDRV only probes AX=7777h. */
            c->flags |= 0x0001; /* CF */
            return;
        }
        if (rt_vector_is_recompiled(c, number) && c->ax.b.h != 0x86 && c->ax.b.h != 0x88) {
            rt_call_interrupt(c, number);
            return;
        }
        machine_bios_int(c, number);
        return;
    case 0x10: case 0x11: case 0x12: case 0x16: case 0x1A: case 0x33:
        machine_bios_int(c, number);
        return;
    default:
        if (rt_vector_is_recompiled(c, number)) {
            rt_call_interrupt(c, number);
            return;
        }
        if (number == 0x08 || number == 0x09) {
            machine_end_of_interrupt(0);
            return;
        }
        /* Vector still points at the BIOS stub (F000h): the guest
         * chained the old handler to a free vector and calls it
         * (DOMO timer handler -> INT 80h = old INT 8; DOR-proven).
         * That is a plain BIOS iret/EOI, not a missing handler. */
        if (rd16(c, 0, (uint16_t)(number * 4 + 2)) == 0xF000) {
            return; /* plain iret; EOI here broke AIR OPEN (CS=0) */
        }
        { static uint8_t logged_int[256];
          if (!logged_int[number]) { logged_int[number] = 1;
            rt_log("INT %02xh: no handler installed (AX=%04xh BX=%04xh)", number, c->ax.x, c->bx.x); } }
        return;
    }
}
