#include <raylib.h>
#include <pnes.h>
#include <ppu.h>

#include <stdio.h>

#define BACK_WIDTH      (PNES_NES_WIDTH * 2)
#define BACK_HEIGHT     (PNES_NES_HEIGHT * 2)

#define WINDOW_WIDTH    BACK_WIDTH
#define WINDOW_HEIGHT   BACK_HEIGHT

static u32 back[BACK_WIDTH * BACK_HEIGHT] = { 0 };

static Texture2D texture;
static bool wait_frame = false;

static const u32 nes_colors[] = 
{
    0xFF7C7C7C, 0xFF0000FC, 0xFF0000BC, 0xF4428BC, 0xFF940084, 0xFFA80020, 0xFFA81000, 0xFF881400,
    0xFF503000, 0xFF007800, 0xFF006800, 0xF005800, 0xFF004058, 0xFF000000, 0xFF000000, 0xFF000000,
    0xFFBCBCBC, 0xFF0078F8, 0xFF0058F8, 0xF6844FC, 0xFFD800CC, 0xFFE40058, 0xFFF83800, 0xFFE45C10,
    0xFFAC7C00, 0xFF00B800, 0xFF00A800, 0xF00A844, 0xFF008888, 0xFF000000, 0xFF000000, 0xFF000000,
    0xFFF8F8F8, 0xFF3CBCFC, 0xFF6888FC, 0xF9878F8, 0xFFF878F8, 0xFFF85898, 0xFFF87858, 0xFFFCA044,
    0xFFF8B800, 0xFFB8F818, 0xFF58D854, 0xF58F898, 0xFF00E8D8, 0xFF787878, 0xFF000000, 0xFF000000,
    0xFFFCFCFC, 0xFFA4E4FC, 0xFFB8B8F8, 0xFD8B8F8, 0xFFF8B8F8, 0xFFF8A4C0, 0xFFF0D0B0, 0xFFFCE0A8,
    0xFFF8D878, 0xFFD8F878, 0xFFB8F8B8, 0xFB8F8D8, 0xFF00FCFC, 0xFFF8D8F8, 0xFF000000, 0xFF000000
};

static void on_frame(pnes_state_t *inst, void *context)
{
    (void)context;

    if(inst->ppu.ctrl & 0x40)
    {
        pnes_fatal("Fix 16x16 sprites.\n");
    }

    // u32 spr_base = (inst->ppu.ctrl & 0x08) ? 0x1000 : 0x0000;
    u32 bg_base  = (inst->ppu.ctrl & 0x10) ? 0x1000 : 0x0000;

    u32 tiles_width  = 32;
    u32 tiles_height = 30;

    for(u32 tile_y = 0; tile_y < tiles_height; ++tile_y)
    {
        for(u32 tile_x = 0; tile_x < tiles_width; ++tile_x)
        {
            u32 tile_off = inst->ppu.ciram[tile_x + (tile_y * tiles_width)] * 16;
            u8 attr = inst->ppu.ciram[0x3C0 + (tile_x>>1) + ((tile_y>>1) * 8)];

            attr = (attr >> (((tile_x & 1) | ((tile_y & 1) << 1)) << 1)) & 0x03;

            for(u32 y = 0; y < 8; ++y)
            {
                u8 lo = inst->chr_table[chr_page_idx(bg_base + (tile_off + y))].data[chr_page_off(bg_base + (tile_off + y))];
                u8 hi = inst->chr_table[chr_page_idx(bg_base + (tile_off + y) + 8)].data[chr_page_off(bg_base + (tile_off + y) + 8)];
                for(u32 x = 0; x < 8; ++x)
                {
                    u32 shift = 7 - x;
                    u32 bit = (lo >> shift) | ((hi >> shift) << 1);

                    back[(x + (tile_x * 8)) + (y + (tile_y * 8)) * BACK_WIDTH] = nes_colors[bit ? inst->ppu.palette[bit + attr] : 0];
                }
            }
        }
    }

    wait_frame = false;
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

static bool read_command()
{
    int last = 0;
    for(;;)
    {
        pnes_dump();
        int c = getchar();
        if('\n' != c)
        {
            while('\n' != getchar());
        }
        else
        {
            if(last)
            {
                c = last;
            }
            else
            {
                continue;
            }
        }
        printf("Got '%c'\n", c);
        last = c;

        if(c == 'q')
        {
            break;
        }
        else if(c == 's')
        {
            pnes_emu_step();
            ppu_update();
        }
        else if(c == 'c')
        {
            for(;;)
            {
                wait_frame = true;

                do
                {
                    pnes_emu_step();
                    ppu_update();
                }
                while(wait_frame);

                redraw();
            }
        }
        else if(c == 'f')
        {
            wait_frame = true;

            do
            {
                pnes_emu_step();
                ppu_update();
                pnes_dump();
            }
            while(wait_frame);

            redraw();
        }
    }
    // draw();
    return 0;    
}

static void run_pnes(void)
{
    for(;;)
    {
        if(WindowShouldClose())
        {
            printf("Window was closed... exiting.\n");
            break;
        }

        read_command();
    }
}



int main(int argc, const char *argv[])
{
    if(argc < 2)
    {
        printf("Usage: %s <rom>\n", argv[0]);
        return 1;
    }

    if(!pnes_initialize())
    {
        printf("Unable to initialize libpnes...\n");
        return 1;
    }

    if(!pnes_load_rom(argv[1]))
    {
        printf("Unable to load rom: %s\n", argv[1]);
        return 1;
    }

    pnes_set_on_frame_callback(on_frame, 0);

    InitWindow(WINDOW_WIDTH, WINDOW_HEIGHT, "PNESEMU");

    memset(back, 0, sizeof(back));

    Image image = { (void *)back, BACK_WIDTH, BACK_HEIGHT, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 };
    texture = LoadTextureFromImage(image);

    run_pnes();

    UnloadImage(image);
    UnloadTexture(texture);
    CloseWindow();

    return 0;
}

