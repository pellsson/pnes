#include <raylib.h>
#include <pnes.h>
#include <ppu.h>

#include <stdio.h>

typedef int (*thread_entrypoint)(uint32_t cpu_id, void *param);

#ifdef PNES_LNX
#include <sys/time.h>
#include <pthread.h>

extern __thread pnes_state_t *pnes;

uint64_t get_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000 + (uint64_t)tv.tv_usec / 1000;
}

#define lock_inc64(v) __sync_fetch_and_add(&v, 1)
typedef void *(*pt_ep)(void *);

#define create_thread(addr, arg) \
{ \
    pthread_t bleed; \
    pthread_create(&bleed, 0, ((pt_ep)(void *)(addr)), (void *)arg); \
}

#elif defined(PNES_WIN)

typedef u32 (*start_addr)(void *);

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

#define lock_inc64(v) _InterlockedIncrement64(&v)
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

static uint32_t thread_trampoline(void *param)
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

    return ep(cpu_id, arg);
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

#define BACK_WIDTH      (PNES_NES_WIDTH * 2)
#define BACK_HEIGHT     (PNES_NES_HEIGHT * 2)

#define WINDOW_WIDTH    BACK_WIDTH
#define WINDOW_HEIGHT   BACK_HEIGHT

static u32 back[BACK_WIDTH * BACK_HEIGHT] = { 0 };

static Texture2D texture;

static bool gui = false;
static bool emulate = false;
static bool step = false;
static bool ffwd = false;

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

// ===== on_frame with sprites (8x8), honoring flips, priority, clipping =====

// Mask bits (keep your existing ones; define left-8 bits if not present)
#ifndef MASK_BACKGROUND
#define MASK_BACKGROUND 0x08
#endif
#ifndef MASK_SPRITES
#define MASK_SPRITES    0x10
#endif
#ifndef MASK_BG_LEFT8
#define MASK_BG_LEFT8   0x02
#endif
#ifndef MASK_SPR_LEFT8
#define MASK_SPR_LEFT8  0x04
#endif

typedef struct {
    u8 nt_y;   // vertical nametable bit (0/1)
    u8 cy;     // coarse Y (0..31)
    u8 fy;     // fine  Y (0..7)
} y_state_t;

typedef struct {
    u8 nt_x;   // horizontal nametable bit (0/1)
    u8 cx;     // coarse X (0..31)
    u8 fx;     // fine  X (0..7)
} x_state_t;

static pnes_inline u8 chr_read8(const pnes_state_t *inst, u16 addr)
{
    const u32 idx = chr_page_idx(addr);
    return inst->chr_table[idx].data[ chr_page_off(addr) ];
}

static pnes_inline u16 ciram_index_for_nt_addr(const pnes_state_t *inst, u16 nt_addr)
/* Map $2000-$2FFF to CIRAM[0..0x7FF] using cart mirroring. */
{
    if (inst->mirroring == mirroring_vertical) {
        return (u16)(nt_addr & 0x07FF);
    } else { // mirroring_horizontal
        return (u16)(((nt_addr >> 1) & 0x0400) + (nt_addr & 0x03FF));
    }
}

static pnes_inline u8 nt_read8(const pnes_state_t *inst, u16 nt_addr)
{
    return inst->ppu.ciram[ ciram_index_for_nt_addr(inst, nt_addr) ];
}

// Your push-before-mutate model: pick earliest-future update for time 'clk'.
// If we've passed all updates, use the live PPU.t / PPU.x (current).
static pnes_inline void pick_scroll_prewrite(const pnes_state_t *inst, u64 clk,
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

// Exact vertical stepping (PPU inc_y rules)
static pnes_inline y_state_t ppu_advance_y(u8 nt_y0, u8 cy0, u8 fy0, u32 lines)
{
    y_state_t s = { (u8)(nt_y0 & 1), (u8)(cy0 & 31), (u8)(fy0 & 7) };
    while (lines--) {
        if (s.fy < 7) {
            ++s.fy;
        } else {
            s.fy = 0;
            if (s.cy == 29)      { s.cy = 0; s.nt_y ^= 1; }
            else if (s.cy == 31) { s.cy = 0; } // no toggle at 31->0
            else                 { ++s.cy; }
        }
    }
    return s;
}

// Exact horizontal stepping (coarseX/fineX with NT bit toggle at 31->0)
static pnes_inline x_state_t ppu_advance_x(u8 nt_x0, u8 cx0, u8 fx0, u32 add_pixels)
{
    x_state_t s;
    const u32 xpix = (u32)fx0 + add_pixels;   // pixels advanced this scanline
    s.fx = (u8)(xpix & 7);

    u32 cx = (u32)cx0 + (xpix >> 3);
    u8 nt_x = (u8)(nt_x0 & 1);

    if (cx >= 32) {
        cx   -= 32;
        nt_x ^= 1;
    }
    s.cx = (u8)cx;
    s.nt_x = nt_x;
    return s;
}

static void on_frame(pnes_state_t *inst, void *context)
{
    (void)context;

    if (inst->ppu.ctrl & 0x40) {
        pnes_fatal("Fix 16x16 sprites.\n"); // only 8x8 supported here
    }

    // Pattern table bases
    const u16 bg_base  = (inst->ppu.ctrl & 0x10) ? 0x1000 : 0x0000;
    const u16 spr_base8   = (inst->ppu.ctrl & 0x08) ? 0x1000 : 0x0000; // 8x8 base

    // Visible area
    const u32 VIS_W = 256;
    const u32 VIS_H = 240;

    const u64 frame_clk0 = inst->frame_start_clk;

    // $2001 mask flags
    const u8 show_bg      = (inst->ppu.mask & MASK_BACKGROUND) ? 1 : 0;
    const u8 show_spr     = (inst->ppu.mask & MASK_SPRITES)    ? 1 : 0;
    const u8 bg_left_on   = (inst->ppu.mask & MASK_BG_LEFT8)   ? 1 : 0;
    const u8 spr_left_on  = (inst->ppu.mask & MASK_SPR_LEFT8)  ? 1 : 0;

    // Per-pixel "is background nonzero" (for sprite priority test)
    static u8 bg_opaque[256 * 240];
    // We’ll fill this during BG pass.

    // ===== Background pass (with scroll timeline) =====
    u32 next_u = 0; // moving pointer into t_update timeline

    for (u32 sy = 0; sy < VIS_H; ++sy) {
        for (u32 sx = 0; sx < VIS_W; ++sx) {
            const u64 clk = frame_clk0 + (u64)PNES_PPU_TO_MASTER((u64)sx + (u64)sy * (u64)PPU_W);

            ppu_addr_t t; u32 fine_x;
            pick_scroll_prewrite(inst, clk, &next_u, &t, &fine_x);

            // Compute exact scrolled X/Y at this pixel
            const y_state_t y = ppu_advance_y((u8)((t.nt >> 1) & 1), (u8)t.cy, (u8)t.y, sy);
            const x_state_t x = ppu_advance_x((u8)(t.nt & 1),        (u8)t.cx, (u8)fine_x, sx);

            // Select nametable (XOR toggles)
            const u8  nt_sel  = (u8)((y.nt_y << 1) | x.nt_x);
            const u16 nt_base = (u16)(0x2000 + ((u16)nt_sel * 0x400));

            // Tile coords within NT
            const u32 nt_tx = x.cx;                  // 0..31
            const u32 nt_ty = (u32)(y.cy % 30);      // 0..29

            // Fetch tile index & attribute
            const u16 nt_addr = (u16)(nt_base + nt_tx + nt_ty * 32);
            const u8  tile_id = nt_read8(inst, nt_addr);

            const u16 at_addr = (u16)(nt_base + 0x3C0 + (nt_tx >> 2) + (nt_ty >> 2) * 8);
            const u8  at_byte = nt_read8(inst, at_addr);
            const u32 at_shift = ( ((nt_tx & 2) >> 1) | (((nt_ty & 2) >> 1) << 1) ) << 1;
            const u8  at_pal  = (u8)((at_byte >> at_shift) & 0x03);

            // Pattern row (bg) & pixel bit
            const u16 pat_row = (u16)(bg_base + (tile_id * 16) + y.fy);
            const u8  lo = chr_read8(inst, pat_row);
            const u8  hi = chr_read8(inst, (u16)(pat_row + 8));
            const u8  bit = (u8)( ((lo >> (7 - x.fx)) & 1) | (((hi >> (7 - x.fx)) & 1) << 1) );

            // Respect $2001 show BG + left-8 BG flags for opacity test
            const u8 bg_visible_here = (show_bg && (bg_left_on || sx >= 8)) ? 1 : 0;

            const u8 color_index = (bg_visible_here && bit)
                ? inst->ppu.palette[(at_pal << 2) | bit]   // 1..3 from this BG palette
                : inst->ppu.palette[0];                    // universal BG color when bit==0 or BG masked

            bg_opaque[sx + sy * VIS_W] = (bg_visible_here && bit) ? 1 : 0;
            back[sx + sy * BACK_WIDTH] = nes_colors[color_index];
        }
    }

    // ===== Sprite pass (OAM order, lowest index on top) =====
    if (show_spr) {
        const int sprite_8x16 = (inst->ppu.ctrl & 0x20) != 0;   // $2000: 8x16 mode

        // Draw 63..0 so lower index (0) ends up on top
        for (int i = 63; i >= 0; --i) {
            const u8 y_oam = inst->ppu.oam[i].y;
            if (y_oam >= 0xF0) continue;            // hardware hides sprites with Y >= 240

            const int top = (int)y_oam + 1;         // NES quirk: OAM Y is top - 1
            const int x0  = (int)inst->ppu.oam[i].x;
            const u8 tile = inst->ppu.oam[i].tile;
            const u8 attr = inst->ppu.oam[i].attr;

            const int flip_x = (attr & 0x40) != 0;
            const int flip_y = (attr & 0x80) != 0;
            const int behind = (attr & 0x20) != 0;  // 1 = behind BG
            const int pal    =  attr & 0x03;        // sprite palette 0..3

            const int height = sprite_8x16 ? 16 : 8;

            for (int py = 0; py < height; ++py) {
                const int dy = top + py;
                if ((unsigned)dy >= VIS_H) continue;

                const int row_in_sprite = flip_y ? (height - 1 - py) : py;

                u16 base, tile_index;
                u8  row_in_tile;

                if (!sprite_8x16) {
                    base        = spr_base8;
                    tile_index  = tile;
                    row_in_tile = (u8)row_in_sprite;            // 0..7
                } else {
                    // In 8x16: LSB of tile selects pattern table; index is even, then +0/+1
                    base        = (tile & 1) ? 0x1000 : 0x0000;
                    const u8 even = (u8)(tile & 0xFE);
                    const u8 which = (row_in_sprite >= 8);       // 0=top, 1=bottom (after flip)
                    tile_index  = (u16)(even + which);
                    row_in_tile = (u8)(row_in_sprite & 7);
                }

                const u16 pat_row = (u16)(base + tile_index * 16 + row_in_tile);
                const u8 lo = chr_read8(inst, pat_row);
                const u8 hi = chr_read8(inst, (u16)(pat_row + 8));

                for (int px = 0; px < 8; ++px) {
                    const int dx = x0 + px;
                    if ((unsigned)dx >= VIS_W) continue;
                    if (!spr_left_on && dx < 8)     continue;   // left-8 masking

                    const int shift = flip_x ? px : (7 - px);
                    const u8 bit = (u8)(((lo >> shift) & 1) | (((hi >> shift) & 1) << 1));
                    if (!bit) continue;                          // sprite color 0 = transparent

                    if (behind && bg_opaque[dx + dy * VIS_W]) continue;

                    const u8 color_index = inst->ppu.palette[0x10 + (pal << 2) + bit];
                    back[dx + dy * BACK_WIDTH] = nes_colors[color_index];
                }
            }
        }
    }
}

static void redraw(void)
{
    BeginDrawing();
    UpdateTexture(texture, back);

    DrawTexturePro(texture, 
        (Rectangle){ 0.0f, 0.0f, (float)texture.width, (float)texture.height },
        (Rectangle){ 0.0f, 0.0f, (float)WINDOW_WIDTH, (float)WINDOW_HEIGHT }, 
        (Vector2){ 0.0f, 0.0f }, 
        0.0f, 
        WHITE);

    DrawText("This is PNES.", 360, 370, 10, RED);
    EndDrawing();
}

static void run_pnes(void)
{
    uint64_t next_fps = get_ms();
    char fps_text[128] = {0};
    double time_acc = 0.0;
    double last_time_at = (double)next_fps;
    const double frame_time = (1000.0 / 60.0);

    for(;;)
    {
        if(WindowShouldClose())
        {
            printf("Window was closed... exiting.\n");
            break;
        }

        u64 now = get_ms();

        if(emulate)
        {
            if(ffwd)
            {
                pnes_emu_run_frame();
            }
            else
            {
                time_acc += (double)now - last_time_at;

                while (time_acc >= frame_time)
                {
                    pnes_emu_run_frame();
                    time_acc -= frame_time;                    
                }

                last_time_at = (double)now;
            }
        }
        else
        {
            pnes_jit_run_frame();
        }

        ++nes_fps;

        BeginDrawing();

        ClearBackground(BLACK);
        UpdateTexture(texture, back);

        DrawTexturePro(texture, 
            (Rectangle){ 0.0f, 0.0f, (float)texture.width, (float)texture.height },
            (Rectangle){ 0.0f, 0.0f, (float)WINDOW_WIDTH, (float)WINDOW_HEIGHT }, 
            (Vector2){ 0.0f, 0.0f }, 
            0.0f, 
            WHITE);

        DrawText(fps_text, 10, 370, 24, GREEN);
        EndDrawing();

        if(now > next_fps)
        {
            snprintf(fps_text, sizeof(fps_text), "FPS: %lld", nes_fps);
            nes_fps = 0;
            next_fps = now + 1000;
        }
    }
}

static u64 total_frames = 0;
static u64 frames = 0;

static void *system_alloc(size_t n, void *context)
{
    (void)context;
    return alloc_numa(n, 0);
}

static void *system_alloc_exec(size_t n, void *context)
{
    (void)context;
    return alloc_numa(n, 1);
}

static void system_free(void *p, size_t n, void *context)
{
    (void)context;
    numa_free(p, n);
}

static int gogo_bajs(uint32_t cpu_id, void *p)
{
    printf("Initializing core: %d\n", cpu_id);

    pheap_alloc_config_t exec_numa = { system_alloc_exec, system_free, NULL };
    pheap_alloc_config_t alloc_numa = { system_alloc, system_free, NULL };

    if(!pnes_initialize(&alloc_numa, &exec_numa))
    {
        printf("Unable to initialize libpnes...\n");
        goto cleanup;
    }

    if(!pnes_load_rom((const char *)p))
    {
        printf("Unable to load rom: %s\n", (char *)p);
        goto cleanup;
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

       lock_inc64(frames);
   }

cleanup:
   return 1;
}

int main(int argc, const char *argv[])
{
    if(argc < 2)
    {
        printf("Usage: %s <rom> [options]\n", argv[0]);
        return 1;
    }

    bool gogo = false;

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
        else
        {
            pnes_fatal("No idea what '%s' does...?\n", argv[i]);
        }
    }

    const char *rom = argv[1];

    if(!pnes_initialize(NULL, NULL))
    {
        printf("Unable to initialize libpnes...\n");
        return 1;
    }

    if(!pnes_load_rom(rom))
    {
        printf("Unable to load rom: %s\n", argv[1]);
        return 1;
    }

    if(!gui)
    {
#if 0
        printf("Press something to gogo %p...\n", pnes->ram + 0x86);
        getchar();

        if(gogo)
        {
            // rom is unsafe here, but whatever.
            for_each_cpu(gogo_bajs, (void *)rom);
        }
#endif
        uint64_t next_fps = get_ms() + 1000;
        for(;;)
        {
#if 0            
            printf("[%lld] Main %02X:%02X:%02X, H:%02X, V:%02X\n",
                total_frames, pnes->ram[0x770], pnes->ram[0x772], pnes->ram[0x0e], pnes->ram[0x73F], pnes->ram[0x740]);
			printf(" Player_X_Position: 0x%02X (%p)\n", pnes->ram[0x86], pnes->ram + 0x86);
#endif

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

            lock_inc64(frames);

            if(get_ms() >= next_fps)
            {
                printf("FPS: %lld\n", frames);
                next_fps = get_ms() + 1000;
                frames = 0;
            }

            ++total_frames;
        }
    }
    else
    {
        pnes_set_on_frame_callback(on_frame, 0);

        InitWindow(WINDOW_WIDTH, WINDOW_HEIGHT, "PNESEMU");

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


