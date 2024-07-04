#include <raylib.h>
#include <pnes.h>
#include <ppu.h>

#include <stdio.h>

#include <sys/time.h>

#define WINDOW_WIDTH 800
#define WINDOW_HEIGHT 600

static uint64_t get_ms(void)
{
    struct timeval current_time;
    gettimeofday(&current_time, NULL);
    return (uint64_t)((current_time.tv_sec * 1000L) + (current_time.tv_usec / 1000L));
}

static void draw()
{
    uint8_t back[PNES_NES_WIDTH * PNES_NES_HEIGHT * 4] = { 0 };

    InitWindow(WINDOW_WIDTH, WINDOW_HEIGHT, "PNESEMU");

    Image image = { (void *)back, PNES_NES_WIDTH, PNES_NES_HEIGHT, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 };
    Texture2D texture = LoadTextureFromImage(image);

    uint32_t fps = 0;
    uint64_t fps_next = get_ms() + 1000;

    while(!WindowShouldClose())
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

        if(get_ms() >= fps_next)
        {
            printf("FPS: %d\n", fps);
            fps_next = get_ms() + 1000;
            fps = 0;
        }

        ++fps;
    }

    UnloadImage(image);
    UnloadTexture(texture);
    CloseWindow();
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

        if(c == 'q') { break; }
        else if(c == 's')
        {
            pnes_emu_step();
            ppu_update();
        }
        else if(c == 'g')
        {
            for(;;)
            {
                pnes_emu_step();
                ppu_update();
                pnes_dump();
            }   
        }
    }
    // draw();
    return 0;
}

