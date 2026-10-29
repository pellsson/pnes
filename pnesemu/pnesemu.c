#include <raylib.h>
#include <pnes.h>
#include <ppu.h>
#include <graph.h>
#include <recording_fm2.h>

#include <stdio.h>
#include <stdlib.h>

typedef int (*thread_entrypoint)(uint32_t cpu_id, void *param);

#ifdef PNES_LNX
#include <sys/time.h>
#include <sys/mman.h>
#include <unistd.h>
#include <pthread.h>
#include <sched.h>

extern __thread pnes_state_t *pnes;

uint64_t get_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000 + (uint64_t)tv.tv_usec / 1000;
}

#define lock_inc64(v) __sync_fetch_and_add(&v, 1)
#define sleep_ms(ms) usleep((useconds_t)(ms) * 1000)
#define PNESEMU_ALIGN64 __attribute__((aligned(64)))
typedef void *(*pt_ep)(void *);

#define create_thread(addr, arg) \
{ \
    pthread_t bleed; \
    pthread_create(&bleed, 0, ((pt_ep)(void *)(addr)), (void *)arg); \
}

static void *alloc_numa(size_t n, int exec)
{
    int prot = PROT_READ | PROT_WRITE;
    if (exec) prot |= PROT_EXEC;
    return mmap(NULL, n, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
}

static void numa_free(void *p, size_t n)
{
    munmap(p, n);
}

struct linux_thread_ctx {
    uint32_t cpu_id;
    thread_entrypoint ep;
    void *arg;
};

static void *linux_thread_trampoline(void *p)
{
    struct linux_thread_ctx *ctx = (struct linux_thread_ctx *)p;
    uint32_t cpu_id = ctx->cpu_id;
    thread_entrypoint ep = ctx->ep;
    void *arg = ctx->arg;
    free(ctx);

    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(cpu_id, &cpuset);
    pthread_setaffinity_np(pthread_self(), sizeof(cpuset), &cpuset);

    ep(cpu_id, arg);
    return NULL;
}

static void for_each_cpu(thread_entrypoint ep, void *arg)
{
    long ncpus = sysconf(_SC_NPROCESSORS_ONLN);
    for (uint32_t i = 0; i < (uint32_t)ncpus; i++)
    {
        struct linux_thread_ctx *ctx = malloc(sizeof(*ctx));
        ctx->cpu_id = i;
        ctx->ep = ep;
        ctx->arg = arg;
        pthread_t t;
        pthread_create(&t, NULL, linux_thread_trampoline, ctx);
        pthread_detach(t);
    }
}

#elif defined(PNES_WIN)

typedef void *(*start_addr)(void *);

typedef struct _SYSTEM_INFO {
  union {
    uint32_t dwOemId;
    struct {
      uint16_t wProcessorArchitecture;
      uint16_t wReserved;
    } DUMMYSTRUCTNAME;
  } DUMMYUNIONNAME;
  uint32_t     dwPageSize;
  void *    lpMinimumApplicationAddress;
  void *    lpMaximumApplicationAddress;
  uintptr_t dwActiveProcessorMask;
  uint32_t  dwNumberOfProcessors;
  uint32_t  dwProcessorType;
  uint32_t  dwAllocationGranularity;
  uint16_t  wProcessorLevel;
  uint16_t  wProcessorRevision;
} SYSTEM_INFO, *LPSYSTEM_INFO;

typedef struct _GROUP_AFFINITY {
  uint64_t  Mask;
  uint16_t  Group;
  uint16_t  Reserved[3];
} GROUP_AFFINITY, *PGROUP_AFFINITY;

typedef struct _PROCESSOR_NUMBER {
  uint16_t Group;
  uint8_t Number;
  uint8_t Reserved;
} PROCESSOR_NUMBER, *PPROCESSOR_NUMBER;

__declspec(dllimport) int GetNumaProcessorNodeEx(PPROCESSOR_NUMBER Processor, uint16_t *NodeNumber);
__declspec(dllimport) void GetCurrentProcessorNumberEx(PPROCESSOR_NUMBER proc);
__declspec(dllimport) void *VirtualAllocExNuma(void *hProcess, void *lpAddress, size_t dwSize, uint32_t flAllocationType, uint32_t flProtect, uint32_t nndPreferred);
__declspec(dllimport) int VirtualFree(void *lpAddress, size_t dwSize, uint32_t dwFreeType);

__declspec(dllimport) uint16_t GetActiveProcessorGroupCount(void);
__declspec(dllimport) uint32_t GetActiveProcessorCount(uint16_t group);
__declspec(dllimport) void *GetCurrentProcess();
__declspec(dllimport) void *GetCurrentThread();
__declspec(dllimport) void CloseHandle(void *handle);
__declspec(dllimport) int GetSystemInformation(SYSTEM_INFO *si);
__declspec(dllimport) int SetThreadGroupAffinity(void *thread, const GROUP_AFFINITY *group, PGROUP_AFFINITY prev_group);

__declspec(dllimport) u64 GetTickCount64(void);
__declspec(dllimport) void *CreateThread(void *, void *, start_addr, void *, void *, void *);
__declspec(dllimport) void Sleep(uint32_t ms);

#define lock_inc64(v) _InterlockedIncrement64(&v)
#define sleep_ms(ms) Sleep((uint32_t)(ms))
#define PNESEMU_ALIGN64 __declspec(align(64))
#define create_thread(addr, arg) CreateThread(0, 0, addr, (void *)arg, 0, 0)
#define get_ms GetTickCount64

typedef struct thread_ctx
{
    uint32_t cpu_id;
    uint16_t group;
    uint32_t cpu;
    thread_entrypoint ep;
    void *arg;
}
thread_ctx_t;

static void *thread_trampoline(void *param)
{
    GROUP_AFFINITY affinity = {0};
    thread_ctx_t *ctx = param;

    affinity.Group = ctx->group;
    affinity.Mask = 1ULL << ctx->cpu;

    SetThreadGroupAffinity(GetCurrentThread(), &affinity, NULL);

    uint32_t cpu_id = ctx->cpu_id;
    void *arg = ctx->arg;
    thread_entrypoint ep = ctx->ep;
    
    free(ctx);

    return (void *)(uintptr_t)ep(cpu_id, arg);
}

static void for_each_cpu(thread_entrypoint ep, void *arg)
{
    uint16_t group_count = GetActiveProcessorGroupCount();
    uint32_t cpu_id = 0;

    for (uint16_t group = 0; group < group_count; group++)
    {
        uint32_t cpu_count = GetActiveProcessorCount(group);
        for (uint32_t cpu = 0; cpu < cpu_count; cpu++)
        {
            struct thread_ctx *ctx = malloc(sizeof(*ctx));
            ctx->cpu_id = cpu_id;
            ctx->group = group;
            ctx->cpu = cpu;
            ctx->ep = ep;
            ctx->arg = arg;
            CloseHandle(CreateThread(NULL, 0, thread_trampoline, ctx, 0, NULL));
        }
    }
}

typedef uint32_t numa_node_t;

static uint32_t get_numa_node(void)
{
    PROCESSOR_NUMBER proc;

    uint32_t node = 0;
    GetCurrentProcessorNumberEx(&proc);
    GetNumaProcessorNodeEx(&proc, (uint16_t *)&node);

    return node;
}

static void *alloc_numa(size_t n, int exec)
{
    // PAGE_EXECUTE_READWRITE : PAGE_READWRITE
    uint32_t protect = exec ? 0x40 : 0x04;
    // COMMIT | RESERVE, 
    return VirtualAllocExNuma(GetCurrentProcess(), NULL, n, 0x00001000 | 0x00002000, protect, get_numa_node());
}

static void numa_free(void *p, size_t n)
{
    // MEM_RELEASE
    VirtualFree(p, n, 0x8000);
}

#endif

#define BACK_WIDTH      PNES_NES_WIDTH
#define BACK_HEIGHT     PNES_NES_HEIGHT

static u32 back[BACK_WIDTH * BACK_HEIGHT] = { 0 };

static Texture2D texture;

static bool gui = false;
static bool emulate = false;
static bool step = false;
static bool ffwd = false;

// --scale <f>: window is the NES resolution scaled by this factor (aspect preserved).
static float win_scale = 2.0f;
static int win_w = PNES_NES_WIDTH * 2;
static int win_h = PNES_NES_HEIGHT * 2;

// Fixed-height stats panel drawn below the game (not over it).
#define HUD_PANEL_H 150

// --replay <file.fm2>: play back a movie. Runs under whatever mode the other flags select.
static const char *replay_path = NULL;
static pnes_recording_t *g_rec = NULL;
// --repeat: when the movie ends, restart the console (per the movie) and play it again.
static bool replay_repeat = false;

#define rgb_u32(r, g, b) \
    (0xFF000000 | (((b) & 0xFF) << 16) | (((g) & 0xFF) << 8) | ((r) & 0xFF))

static const u32 nes_colors[] = 
{
    rgb_u32(0x7C, 0x7C, 0x7C), rgb_u32(0x00, 0x00, 0xFC), rgb_u32(0x00, 0x00, 0xBC), rgb_u32(0x44, 0x28, 0xBC), rgb_u32(0x94, 0x00, 0x84), rgb_u32(0xA8, 0x00, 0x20), rgb_u32(0xA8, 0x10, 0x00), rgb_u32(0x88, 0x14, 0x00),
    rgb_u32(0x50, 0x30, 0x00), rgb_u32(0x00, 0x78, 0x00), rgb_u32(0x00, 0x68, 0x00), rgb_u32(0x00, 0x58, 0x00), rgb_u32(0x00, 0x40, 0x58), rgb_u32(0x00, 0x00, 0x00), rgb_u32(0x00, 0x00, 0x00), rgb_u32(0x00, 0x00, 0x00),
    rgb_u32(0xBC, 0xBC, 0xBC), rgb_u32(0x00, 0x78, 0xF8), rgb_u32(0x00, 0x58, 0xF8), rgb_u32(0x68, 0x44, 0xFC), rgb_u32(0xD8, 0x00, 0xCC), rgb_u32(0xE4, 0x00, 0x58), rgb_u32(0xF8, 0x38, 0x00), rgb_u32(0xE4, 0x5C, 0x10),
    rgb_u32(0xAC, 0x7C, 0x00), rgb_u32(0x00, 0xB8, 0x00), rgb_u32(0x00, 0xA8, 0x00), rgb_u32(0x00, 0xA8, 0x44), rgb_u32(0x00, 0x88, 0x88), rgb_u32(0x00, 0x00, 0x00), rgb_u32(0x00, 0x00, 0x00), rgb_u32(0x00, 0x00, 0x00),
    rgb_u32(0xF8, 0xF8, 0xF8), rgb_u32(0x3C, 0xBC, 0xFC), rgb_u32(0x68, 0x88, 0xFC), rgb_u32(0x98, 0x78, 0xF8), rgb_u32(0xF8, 0x78, 0xF8), rgb_u32(0xF8, 0x58, 0x98), rgb_u32(0xF8, 0x78, 0x58), rgb_u32(0xFC, 0xA0, 0x44),
    rgb_u32(0xF8, 0xB8, 0x00), rgb_u32(0xB8, 0xF8, 0x18), rgb_u32(0x58, 0xD8, 0x54), rgb_u32(0x58, 0xF8, 0x98), rgb_u32(0x00, 0xE8, 0xD8), rgb_u32(0x78, 0x78, 0x78), rgb_u32(0x00, 0x00, 0x00), rgb_u32(0x00, 0x00, 0x00),
    rgb_u32(0xFC, 0xFC, 0xFC), rgb_u32(0xA4, 0xE4, 0xFC), rgb_u32(0xB8, 0xB8, 0xF8), rgb_u32(0xD8, 0xB8, 0xF8), rgb_u32(0xF8, 0xB8, 0xF8), rgb_u32(0xF8, 0xA4, 0xC0), rgb_u32(0xF0, 0xD0, 0xB0), rgb_u32(0xFC, 0xE0, 0xA8),
    rgb_u32(0xF8, 0xD8, 0x78), rgb_u32(0xD8, 0xF8, 0x78), rgb_u32(0xB8, 0xF8, 0xB8), rgb_u32(0xB8, 0xF8, 0xD8), rgb_u32(0x00, 0xFC, 0xFC), rgb_u32(0xF8, 0xD8, 0xF8), rgb_u32(0x00, 0x00, 0x00), rgb_u32(0x00, 0x00, 0x00)
};

static u64 nes_fps = 0;

#define MASK_BACKGROUND 0x08
#define MASK_SPRITES    0x10
#define MASK_BG_LEFT8   0x02
#define MASK_SPR_LEFT8  0x04

static pnes_inline u8 chr_read8(const pnes_state_t *inst, u16 addr)
{
    const u32 idx = chr_page_idx(addr);
    return inst->chr_table[idx].data[ chr_page_off(addr) ];
}

static pnes_inline u16 ciram_index_for_nt_addr(const pnes_state_t *inst, u16 nt_addr)
{
    if (inst->mirroring == mirroring_vertical) {
        return (u16)(nt_addr & 0x07FF);
    } else {
        return (u16)(((nt_addr >> 1) & 0x0400) + (nt_addr & 0x03FF));
    }
}

static pnes_inline u8 nt_read8(const pnes_state_t *inst, u16 nt_addr)
{
    return inst->ppu.ciram[ ciram_index_for_nt_addr(inst, nt_addr) ];
}

/* Resolve scroll state for a given master clock using the pre-write timeline.
   Walks forward consuming updates that have already happened (clk >= update.clk),
   then uses the next future update’s pre-write values, or falls back to live PPU.t/x. */
static pnes_inline void resolve_scroll(const pnes_state_t *inst, u64 clk,
                                       u32 *io_next_u, ppu_addr_t *out_t, u32 *out_x)
{
    const u32 n = inst->ppu.num_t_updates;
    while (*io_next_u < n && clk >= inst->ppu.t_updates[*io_next_u].clk)
        ++(*io_next_u);

    if (*io_next_u < n) {
        const t_update_t *u = &inst->ppu.t_updates[*io_next_u];
        out_t->reg = u->t.reg;
        *out_x     = u->x;
    } else {
        out_t->reg = inst->ppu.t.reg;
        *out_x     = inst->ppu.x;
    }
}

static void on_frame(pnes_state_t *inst, void *context)
{
    (void)context;

    const u16 bg_base  = (inst->ppu.ctrl & 0x10) ? 0x1000 : 0x0000;
    const u16 spr_base8 = (inst->ppu.ctrl & 0x08) ? 0x1000 : 0x0000;
    const int sprite_8x16 = (inst->ppu.ctrl & 0x20) != 0;

    const u8 show_bg     = (inst->ppu.mask & MASK_BACKGROUND) ? 1 : 0;
    const u8 show_spr    = (inst->ppu.mask & MASK_SPRITES)    ? 1 : 0;
    const u8 bg_left_on  = (inst->ppu.mask & MASK_BG_LEFT8)   ? 1 : 0;
    const u8 spr_left_on = (inst->ppu.mask & MASK_SPR_LEFT8)  ? 1 : 0;

    const u64 frame_clk0 = inst->frame_start_clk;
    const u32 bg_color = nes_colors[inst->ppu.palette[0]];

    static u8 bg_opaque[256 * 240];

    /* ===== Precompute per-scanline scroll state =====
       At most 16 scroll updates per frame. We resolve once per scanline
       (at the start-of-scanline clock) instead of per pixel. */
    typedef struct {
        ppu_addr_t t;
        u32 fine_x;
    } scanline_scroll_t;

    scanline_scroll_t sl_scroll[240];
    {
        u32 next_u = 0;
        for (u32 sy = 0; sy < 240; ++sy) {
            const u64 clk = frame_clk0 + (u64)PNES_PPU_TO_MASTER((u64)sy * (u64)PPU_W);
            resolve_scroll(inst, clk, &next_u, &sl_scroll[sy].t, &sl_scroll[sy].fine_x);
        }
    }

    /* ===== Background pass: tile-based ===== */
    for (u32 sy = 0; sy < 240; ++sy) {
        u32 *row_back = back + sy * BACK_WIDTH;
        u8 *row_opaque = bg_opaque + sy * 256;

        if (!show_bg) {
            /* No background — fill with universal BG color, mark all transparent */
            for (u32 sx = 0; sx < 256; ++sx) {
                row_back[sx] = bg_color;
                row_opaque[sx] = 0;
            }
            continue;
        }

        const ppu_addr_t base_t = sl_scroll[sy].t;
        const u32 fine_x = sl_scroll[sy].fine_x;

        /* Compute Y scroll state for this scanline by advancing sy lines from base_t.
           PPU inc_y rules: fine Y increments first, then coarse Y with NT toggle at 29. */
        u8 fy = (u8)base_t.y;
        u8 cy = (u8)base_t.cy;
        u8 nt_y = (u8)((base_t.nt >> 1) & 1);

        for (u32 lines = sy; lines > 0; ) {
            /* Advance in bulk when possible: remaining fine Y steps to next coarse row */
            u32 fy_left = 7 - fy;
            if (lines <= fy_left) {
                fy += (u8)lines;
                break;
            }
            /* Cross into next coarse row */
            lines -= (fy_left + 1);
            fy = 0;
            if (cy == 29)      { cy = 0; nt_y ^= 1; }
            else if (cy == 31) { cy = 0; }
            else               { ++cy; }
        }

        const u32 nt_ty = (u32)(cy % 30);
        const u16 pat_fine_y = (u16)fy;

        /* X scroll state: start from base_t, advance by fine_x offset per tile */
        u8 cx = (u8)base_t.cx;
        u8 nt_x = (u8)(base_t.nt & 1);
        const u8 fx0 = (u8)fine_x;

        /* If fine_x != 0, the first tile is partial (8-fx0 pixels visible),
           then 31 full tiles, then potentially a partial last tile.
           Total pixels: (8-fx0) + 31*8 + fx0 = 256. So 33 tile fetches cover 256 px. */

        u32 sx = 0;

        for (u32 tile_col = 0; sx < 256; ++tile_col) {
            /* Current nametable address */
            const u8  nt_sel  = (u8)((nt_y << 1) | nt_x);
            const u16 nt_base = (u16)(0x2000 + (u16)nt_sel * 0x400);

            /* Tile and attribute fetch */
            const u16 nt_addr = (u16)(nt_base + cx + nt_ty * 32);
            const u8  tile_id = nt_read8(inst, nt_addr);

            const u16 at_addr = (u16)(nt_base + 0x3C0 + (cx >> 2) + (nt_ty >> 2) * 8);
            const u8  at_byte = nt_read8(inst, at_addr);
            const u32 at_shift = (((cx & 2) >> 1) | (((nt_ty & 2) >> 1) << 1)) << 1;
            const u8  at_pal  = (u8)((at_byte >> at_shift) & 0x03);
            const u32 pal_base = (u32)(at_pal << 2);

            /* Pattern row fetch */
            const u16 pat_row = (u16)(bg_base + tile_id * 16 + pat_fine_y);
            const u8  lo = chr_read8(inst, pat_row);
            const u8  hi = chr_read8(inst, (u16)(pat_row + 8));

            /* Determine which pixel columns of this tile to emit */
            u32 px_start = (tile_col == 0) ? fx0 : 0;
            u32 px_end = 8;

            for (u32 px = px_start; px < px_end && sx < 256; ++px, ++sx) {
                const u8 bit = (u8)(((lo >> (7 - px)) & 1) | (((hi >> (7 - px)) & 1) << 1));
                const u8 visible = (bg_left_on || sx >= 8) ? 1 : 0;

                if (visible && bit) {
                    row_back[sx] = nes_colors[inst->ppu.palette[pal_base | bit]];
                    row_opaque[sx] = 1;
                } else {
                    row_back[sx] = bg_color;
                    row_opaque[sx] = 0;
                }
            }

            /* Advance coarse X, toggling horizontal nametable at wrap */
            if (++cx >= 32) {
                cx = 0;
                nt_x ^= 1;
            }
        }
    }

    /* ===== Sprite pass (OAM order, lowest index on top) ===== */
    if (show_spr) {
        /* Draw 63..0 so lower index (0) ends up on top */
        for (int i = 63; i >= 0; --i) {
            const u8 y_oam = inst->ppu.oam[i].y;
            if (y_oam >= 0xF0) continue;

            const int top = (int)y_oam + 1;
            const int x0  = (int)inst->ppu.oam[i].x;
            const u8 tile = inst->ppu.oam[i].tile;
            const u8 attr = inst->ppu.oam[i].attr;

            const int flip_x = (attr & 0x40) != 0;
            const int flip_y = (attr & 0x80) != 0;
            const int behind = (attr & 0x20) != 0;
            const int pal    =  attr & 0x03;

            const int height = sprite_8x16 ? 16 : 8;

            for (int py = 0; py < height; ++py) {
                const int dy = top + py;
                if ((unsigned)dy >= 240) continue;

                const int row_in_sprite = flip_y ? (height - 1 - py) : py;

                u16 base, tile_index;
                u8  row_in_tile;

                if (!sprite_8x16) {
                    base        = spr_base8;
                    tile_index  = tile;
                    row_in_tile = (u8)row_in_sprite;
                } else {
                    base        = (tile & 1) ? 0x1000 : 0x0000;
                    const u8 even = (u8)(tile & 0xFE);
                    const u8 which = (row_in_sprite >= 8);
                    tile_index  = (u16)(even + which);
                    row_in_tile = (u8)(row_in_sprite & 7);
                }

                const u16 pat_row = (u16)(base + tile_index * 16 + row_in_tile);
                const u8 lo = chr_read8(inst, pat_row);
                const u8 hi = chr_read8(inst, (u16)(pat_row + 8));

                u32 *spr_row_back = back + dy * BACK_WIDTH;

                for (int px = 0; px < 8; ++px) {
                    const int dx = x0 + px;
                    if ((unsigned)dx >= 256) continue;
                    if (!spr_left_on && dx < 8) continue;

                    const int shift = flip_x ? px : (7 - px);
                    const u8 bit = (u8)(((lo >> shift) & 1) | (((hi >> shift) & 1) << 1));
                    if (!bit) continue;

                    if (behind && bg_opaque[dx + dy * 256]) continue;

                    const u8 color_index = inst->ppu.palette[0x10 + (pal << 2) + bit];
                    spr_row_back[dx] = nes_colors[color_index];
                }
            }
        }
    }
}

static void run_pnes(void)
{
    uint64_t next_fps = get_ms();
    char fps_text[128] = {0};
    double time_acc = 0.0;
    double last_time_at = (double)next_fps;
    const double frame_time = (1000.0 / 60.0);
    u64 ui_frame = 0;
    bool paused = false;

    // F1/F2: single-slot save state. replay_frame lives outside the snapshot, so stash it
    // alongside to keep replay in sync across a load.
    pnes_snapshot_t *snap = NULL;
    bool have_snap = false;
    u32 snap_replay_frame = 0;

    for(;;)
    {
        if(WindowShouldClose())
        {
            printf("Window was closed... exiting.\n");
            break;
        }

        // Space toggles pause; '.' steps one frame while paused (TASeditor groundwork).
        if(IsKeyPressed(KEY_SPACE))  paused = !paused;
        const bool do_step = IsKeyPressed(KEY_PERIOD);

        // Shift+F1 saves the single snapshot, F1 restores it.
        if(IsKeyPressed(KEY_F1))
        {
            if(IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT))
            {
                if(!snap)
                {
                    snap = pnes_snapshot_create();
                }
                if(snap)
                {
                    pnes_snapshot_save(snap);
                    snap_replay_frame = pnes->replay_frame;
                    have_snap = true;
                }
            }
            else if(have_snap)
            {
                pnes_snapshot_load(snap);
                pnes->replay_frame = snap_replay_frame;
            }
        }

        // TEMP TEST: F4/F3 nudge the replay cursor by +/-1 to check the "input is one frame
        // late" theory. Remove after testing.
        if(IsKeyPressed(KEY_F4))
        {
            pnes->replay_frame++;
        }
        if(IsKeyPressed(KEY_F3) && pnes->replay_frame > 0)
        {
            pnes->replay_frame--;
        }

        if(!replay_path) // during replay the start-of-frame callback drives input.
        {
            u8 pad = 0;
            if(IsKeyDown(KEY_X))      pad |= 0x01;
            if(IsKeyDown(KEY_Z))      pad |= 0x02;
            if(IsKeyDown(KEY_A))      pad |= 0x04;
            if(IsKeyDown(KEY_S))      pad |= 0x08;
            if(IsKeyDown(KEY_UP))     pad |= 0x10;
            if(IsKeyDown(KEY_DOWN))   pad |= 0x20;
            if(IsKeyDown(KEY_LEFT))   pad |= 0x40;
            if(IsKeyDown(KEY_RIGHT))  pad |= 0x80;
            pnes_set_input(0, pad);
        }

        u64 now = get_ms();

        // How many frames to emulate this iteration: none while paused (one on '.'),
        // otherwise free-run (jit / emu+ffwd) or wall-clock paced (emu).
        u32 frames_to_run;
        if(paused)
        {
            frames_to_run = do_step ? 1 : 0;
            last_time_at = (double)now; // don't accumulate a catch-up burst while paused
        }
        else if(emulate && !ffwd)
        {
            time_acc += (double)now - last_time_at;
            last_time_at = (double)now;
            frames_to_run = 0;
            while(time_acc >= frame_time)
            {
                ++frames_to_run;
                time_acc -= frame_time;
            }
        }
        else
        {
            frames_to_run = 1;
        }

        for(u32 f = 0; f < frames_to_run; ++f)
        {
            if(emulate)
            {
                pnes_emu_run_frame();
            }
            else
            {
                pnes_jit_run_frame();
            }
            ++nes_fps;
            ++ui_frame;
        }

        BeginDrawing();

        UpdateTexture(texture, back);

        DrawTexturePro(texture,
            (Rectangle){ 0.0f, 0.0f, (float)texture.width, (float)texture.height },
            (Rectangle){ 0.0f, 0.0f, (float)win_w, (float)win_h },
            (Vector2){ 0.0f, 0.0f },
            0.0f,
            WHITE);

        // Stats panel: a fixed-height black frame below the game (never over it). Lines are
        // a uniform size. During replay, Input is the controller-0 state at the current
        // cursor read live from the recording (FM2 style RLDUTSBA), so F3/F4 update it at once.
        {
            const int fs = 20, lh = 22, hx = 10, hy = win_h + 8;
            char frame_text[64], lag_text[64], input_text[16];
            const char *lines[8];
            Color colors[8];
            int n = 0;

            // replay_frame matches FCEUX's currFrameCounter exactly: both are incremented
            // when the frame's input is applied (before the frame renders), so no offset.
            snprintf(frame_text, sizeof(frame_text), "Frame: %llu",
                replay_path ? (unsigned long long)pnes->replay_frame : (unsigned long long)ui_frame);
            snprintf(lag_text, sizeof(lag_text), "Lag: %u", pnes->lag_frames);

            lines[n] = frame_text; colors[n++] = YELLOW;
            lines[n] = fps_text;   colors[n++] = GREEN;
            lines[n] = lag_text;   colors[n++] = ORANGE;

            if(replay_path)
            {
                // The input applied for the frame being drawn (matches FCEUX's
                // cur_input_display: records[currFrameCounter-1] at draw time).
                const u8 pad = pnes->pad_input_0;
                const char *names = "RLDUTSBA";
                for(int i = 0; i < 8; ++i)
                {
                    input_text[i] = (pad & (1 << (7 - i))) ? names[i] : '.';
                }
                input_text[8] = 0;
                lines[n] = input_text; colors[n++] = SKYBLUE;
            }
            if(paused)
            {
                lines[n] = "PAUSED"; colors[n++] = RED;
            }

            DrawRectangle(0, win_h, win_w, HUD_PANEL_H, BLACK);
            for(int i = 0; i < n; ++i)
            {
                DrawText(lines[i], hx, hy + i * lh, fs, colors[i]);
            }
        }

        EndDrawing();

        if(now > next_fps)
        {
            snprintf(fps_text, sizeof(fps_text), "FPS: %lld", (long long)nes_fps);
            nes_fps = 0;
            next_fps = now + 1000;
        }
    }
}

static u64 total_frames = 0;
static bool gogo = false;

//
// Per worker frame counters, one cache line each, written only by their worker.
//
#define MAX_WORKERS 1024

typedef struct worker_slot
{
    volatile u64 frames;
    u8 pad[56];
}
worker_slot_t;

static PNESEMU_ALIGN64 worker_slot_t worker_slots[MAX_WORKERS];
static const char *worker_rom;

static u64 sum_worker_frames(int nworkers)
{
    u64 total = 0;
    for(int i = 0; i < nworkers; ++i)
    {
        total += worker_slots[i].frames;
    }
    return total;
}

static int bench_seconds = 0;
static int stats_frames = 0;
static const char *blockmap_path = NULL;
static const char *graphs_dir = NULL;
static int graphs_frames = 0;

//
// --stats <frames>: run single threaded and headless, then print the JIT/IO stats.
// Needs a stats=yes build. The first 60 frames are warm-up and not counted.
//
static void run_stats(const char *rom)
{
#ifdef PNES_STATS
    const int warmup = 60;

    if(!pnes_initialize(NULL, NULL) || !pnes_load_rom(rom))
    {
        printf("Unable to initialize / load rom: %s\n", rom);
        exit(1);
    }

    for(int i = 0; i < (warmup + stats_frames); ++i)
    {
        if(warmup == i)
        {
            pnes_stats_reset();
        }

        if(emulate)
        {
            pnes_emu_run_frame();
        }
        else
        {
            pnes_jit_run_frame();
        }
    }

    printf("%s, %s\n", rom, emulate ? "interpreter" : "JIT");
    pnes_stats_dump(stdout);
#else
    (void)rom;
    printf("Built without stats, rebuild with: make-windows.bat stats=yes\n");
#endif
    exit(0);
}

static void *gogo_worker(void *arg)
{
    const char *rom = worker_rom;
    worker_slot_t *slot = worker_slots + (uintptr_t)arg;

    if(!pnes_initialize(NULL, NULL))
    {
        printf("Worker: unable to initialize libpnes\n");
        return NULL;
    }

    if(!pnes_load_rom(rom))
    {
        printf("Worker: unable to load rom: %s\n", rom);
        return NULL;
    }

    if(replay_path)
    {
        // Each worker replays independently (its own TLS pnes cursor). The recording
        // leaks when the worker exits, which is fine: workers run for the process life.
        pnes_recording_t *rec = pnes_recording_load_fm2(replay_path);
        if(rec)
        {
            rec->repeat = replay_repeat;
            pnes_play_recording(rec);
        }
    }

    for(;;)
    {
        if(emulate)
        {
            pnes_emu_run_frame();
        }
        else
        {
            pnes_jit_run_frame();
        }

        slot->frames = slot->frames + 1;
    }

    // return NULL;
}

static int get_num_cpus(void)
{
#ifdef PNES_LNX
    return (int)sysconf(_SC_NPROCESSORS_ONLN);
#else
    uint32_t total = 0;
    uint16_t group_count = GetActiveProcessorGroupCount();
    for (uint16_t group = 0; group < group_count; group++)
    {
        total += GetActiveProcessorCount(group);
    }
    return (int)total;
#endif
}

static int spawn_workers(const char *rom)
{
    int ncpus = get_num_cpus();
    if(ncpus > MAX_WORKERS)
    {
        ncpus = MAX_WORKERS;
    }

    worker_rom = rom;
    for(int i = 0; i < ncpus; ++i)
    {
        create_thread(gogo_worker, (void *)(uintptr_t)i);
    }
    return ncpus;
}

static void run_gogo(const char *rom)
{
    int ncpus = spawn_workers(rom);

    printf("Spawning %d worker%s...\n", ncpus, ncpus > 1 ? "s" : "");
    fflush(stdout);

    u64 last_frames = sum_worker_frames(ncpus);
    u64 last_ms = get_ms();

    for(;;)
    {
        sleep_ms(1000);

        u64 frames = sum_worker_frames(ncpus);
        u64 ms = get_ms();
        u64 fps = (ms > last_ms) ? ((frames - last_frames) * 1000) / (ms - last_ms) : 0;

        printf("FPS: %lld (%d cores)\n", (long long)fps, ncpus);
        fflush(stdout);

        last_frames = frames;
        last_ms = ms;
    }
}

static void run_bench(const char *rom)
{
    int ncpus = get_num_cpus();

    printf("Bench: %d seconds, %d core%s, %s\n",
           bench_seconds, ncpus, ncpus > 1 ? "s" : "",
           emulate ? "interpreter" : "JIT");
    fflush(stdout);

    ncpus = spawn_workers(rom);

    // Let the workers warm up.
    sleep_ms(100);

    u64 start_frames = sum_worker_frames(ncpus);
    uint64_t start = get_ms();

    sleep_ms((u64)bench_seconds * 1000);

    uint64_t elapsed = get_ms() - start;
    u64 frames = sum_worker_frames(ncpus) - start_frames;

    double avg_fps = (double)frames / ((double)elapsed / 1000.0);

    printf("-----------------------------\n");
    printf("Total frames : %lld\n", (long long)frames);
    printf("Elapsed      : %lld ms\n", (long long)elapsed);
    printf("Avg FPS      : %.0f\n", avg_fps);
    printf("Per core     : %.0f\n", avg_fps / ncpus);
    printf("-----------------------------\n");
    fflush(stdout);

    _exit(0);
}

int main(int argc, const char *argv[])
{
    if(argc < 2)
    {
        printf("Usage: %s <rom> [options]\n", argv[0]);
        return 1;
    }

    for(int i = 2; i < argc; ++i)
    {
        if(0 == strcmp(argv[i], "--emu"))
        {
            emulate = true;
        }
        else if(0 == strcmp(argv[i], "--step"))
        {
            step = true;
        }
        else if(0 == strcmp(argv[i], "--gui"))
        {
            gui = true;
        }
        else if(0 == strcmp(argv[i], "--ffwd"))
        {
            ffwd = true;
        }
        else if(0 == strcmp(argv[i], "--gogo"))
        {
            gogo = true;
        }
        else if(0 == strcmp(argv[i], "--bench"))
        {
            if(i + 1 >= argc)
            {
                pnes_fatal("--bench requires a number of seconds\n");
            }
            bench_seconds = atoi(argv[++i]);
            if(bench_seconds <= 0)
            {
                pnes_fatal("--bench requires a positive number of seconds\n");
            }
        }
        else if(0 == strcmp(argv[i], "--stats"))
        {
            if(i + 1 >= argc)
            {
                pnes_fatal("--stats requires a number of frames\n");
            }
            stats_frames = atoi(argv[++i]);
            if(stats_frames <= 0)
            {
                pnes_fatal("--stats requires a positive number of frames\n");
            }
        }
        else if(0 == strcmp(argv[i], "--replay"))
        {
            if(i + 1 >= argc)
            {
                pnes_fatal("--replay requires an FM2 file\n");
            }
            replay_path = argv[++i];
        }
        else if(0 == strcmp(argv[i], "--repeat"))
        {
            replay_repeat = true;
        }
        else if(0 == strcmp(argv[i], "--scale"))
        {
            if(i + 1 >= argc)
            {
                pnes_fatal("--scale requires a factor\n");
            }
            win_scale = (float)atof(argv[++i]);
            if(win_scale <= 0.0f)
            {
                pnes_fatal("--scale requires a positive factor\n");
            }
            win_w = (int)((float)PNES_NES_WIDTH * win_scale);
            win_h = (int)((float)PNES_NES_HEIGHT * win_scale);
        }
        else if(0 == strcmp(argv[i], "--blockmap"))
        {
            if(i + 1 >= argc)
            {
                pnes_fatal("--blockmap requires a file name\n");
            }
            blockmap_path = argv[++i];
        }
        else if(0 == strcmp(argv[i], "--graphs"))
        {
            if(i + 2 >= argc)
            {
                pnes_fatal("--graphs requires a number of frames and an output directory\n");
            }
            graphs_frames = atoi(argv[++i]);
            graphs_dir = argv[++i];
            if(graphs_frames <= 0)
            {
                pnes_fatal("--graphs requires a positive number of frames\n");
            }
        }
        else
        {
            pnes_fatal("No idea what '%s' does...?\n", argv[i]);
        }
    }

    const char *rom = argv[1];

    if(stats_frames > 0)
    {
        run_stats(rom);
    }

    if(bench_seconds > 0)
    {
        run_bench(rom);
        // return 0;
    }

    if(gogo)
    {
        run_gogo(rom);
        // return 0;
    }

    if(!pnes_initialize(NULL, NULL))
    {
        printf("Unable to initialize libpnes...\n");
        return 1;
    }

    //
    // --blockmap <file>: write every compiled block (host range, guest address, code) for
    // host profiling. stats=yes builds only.
    //
    if(blockmap_path)
    {
#ifdef PNES_STATS
        if(!pnes_stats_block_map(blockmap_path))
        {
            printf("Unable to open block map: %s\n", blockmap_path);
            return 1;
        }
#else
        printf("Built without stats, rebuild with: make-windows.bat stats=yes\n");
        return 1;
#endif
    }

    if(!pnes_load_rom(rom))
    {
        printf("Unable to load rom: %s\n", argv[1]);
        return 1;
    }

    //
    // --replay <file.fm2>: validate against the loaded ROM, then feed its input each frame.
    //
    if(replay_path)
    {
        if(NULL == (g_rec = pnes_recording_load_fm2(replay_path)))
        {
            printf("Unable to load replay: %s\n", replay_path);
            return 1;
        }
        g_rec->repeat = replay_repeat;
        pnes_play_recording(g_rec);
    }
    else if(replay_repeat)
    {
        pnes_fatal("--repeat is only valid together with --replay\n");
    }

    //
    // --graphs <frames> <dir>: run <frames> JIT frames, then write region graphs (RESET / NMI /
    // IRQ vectors + the hottest block entries) as JSON for tools/graphview.py. stats=yes builds only.
    //
    if(graphs_dir)
    {
#ifdef PNES_STATS
        const graph_limits_t limits = { 4096, 8, 65536 };
        for(int f = 0; f < graphs_frames; ++f)
        {
            pnes_jit_run_frame();
        }
        return pnes_graph_dump(graphs_dir, &limits, 40) ? 0 : 1;
#else
        printf("Built without stats, rebuild with: make-windows.bat stats=yes\n");
        return 1;
#endif
    }

    if(!gui)
    {
        u64 frames = 0;
        uint64_t next_fps = get_ms() + 1000;
        for(;;)
        {
            if(step)
            {
                getchar();
            }

            if(emulate)
            {
                pnes_emu_run_frame();
            }
            else
            {
                pnes_jit_run_frame();
            }

            ++frames;

            if(get_ms() >= next_fps)
            {
                printf("FPS: %lld\n", (long long)frames);
                next_fps = get_ms() + 1000;
                frames = 0;
            }

            ++total_frames;
        }
    }
    else
    {
        pnes_set_end_of_frame_callback(on_frame, 0);

        InitWindow(win_w, win_h + HUD_PANEL_H, "PNESEMU");

        memset(back, 0, sizeof(back));

        Image image = { (void *)back, BACK_WIDTH, BACK_HEIGHT, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 };
        texture = LoadTextureFromImage(image);

        run_pnes();

        UnloadImage(image);
        UnloadTexture(texture);
        CloseWindow();
    }

    return 0;
}


