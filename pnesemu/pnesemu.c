#include <raylib.h>
#include <pnes.h>
#include <ppu.h>

#include <stdio.h>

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

__declspec(dllimport) u64 GetTickCount64(void);
__declspec(dllimport) u32 CreateThread(void *, void *, start_addr, void *, void *, void *);

#define lock_inc64(v) _InterlockedIncrement64(&v)
#define create_thread(addr, arg) CreateThread(0, 0, addr, (void *)arg, 0, 0)
#define get_ms GetTickCount64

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

static void on_frame(pnes_state_t *inst, void *context)
{
    (void)context;

    if(inst->ppu.ctrl & 0x40)
    {
        pnes_fatal("Fix 16x16 sprites.\n");
    }

    //
    // Draw the background
    //
    u32 bg_base  = (inst->ppu.ctrl & 0x10) ? 0x1000 : 0x0000;

    u32 tiles_width  = 32;
    u32 tiles_height = 30;

    for(u32 tile_y = 0; tile_y < tiles_height; ++tile_y)
    {
        for(u32 tile_x = 0; tile_x < tiles_width; ++tile_x)
        {
            u32 tile_off = inst->ppu.ciram[tile_x + (tile_y * tiles_width)] * 16;
            //if(11 == tile_x && 3 == tile_y && 0x2E == (tile_off/16))
            //{
            //    __debugbreak();
            //}
            u32 attr_x = (tile_x >> 2);
            u32 attr_y = (tile_y >> 2);
            u32 attr_off = 0x3C0 + attr_x + attr_y * 8;
            u8 attr = inst->ppu.ciram[attr_off];

            attr = (attr >> ((((tile_x&3)>>1) | (((tile_y&3)>>1)<<1)) << 1)) & 0x03;

            for(u32 y = 0; y < 8; ++y)
            {
                u8 lo = inst->chr_table[chr_page_idx(bg_base + (tile_off + y))].data[chr_page_off(bg_base + (tile_off + y))];
                u8 hi = inst->chr_table[chr_page_idx(bg_base + (tile_off + y) + 8)].data[chr_page_off(bg_base + (tile_off + y) + 8)];
                for(u32 x = 0; x < 8; ++x)
                {
                    u32 shift = 7 - x;
                    u32 bit = ((lo >> shift) & 0x01) | (((hi >> shift) & 0x01) << 1);

                    u8 color_index = bit ? inst->ppu.palette[bit + attr*4] : inst->ppu.palette[0];
                    back[(x + (tile_x * 8)) + (y + (tile_y * 8)) * BACK_WIDTH] = nes_colors[color_index];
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
            pnes_emu_run_frame();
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

static u32 gogo_bajs(void *p)
{
    (void)p;
    if(!pnes_initialize())
    {
        printf("Unable to initialize libpnes...\n");
        return 1;
    }

    if(!pnes_load_rom((const char *)p))
    {
        printf("Unable to load rom: %s\n", (char *)p);
        return 1;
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
        else
        {
            pnes_fatal("No idea what '%s' does...?\n", argv[i]);
        }
    }

    const char *rom = argv[1];

    if(!pnes_initialize())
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
        printf("Press something to gogo %p...\n", pnes->ram + 0x86);
        getchar();
/*
        for(u32 i = 0; i < 3; ++i)
        {
            create_thread(gogo_bajs, rom);
        }
*/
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

            if(next_fps < get_ms())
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


