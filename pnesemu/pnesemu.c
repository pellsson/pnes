#include <raylib.h>

int main(void)
{
    InitWindow(800, 600, "PNESEMU");
    while(!WindowShouldClose())
    {
        BeginDrawing();
            ClearBackground(RAYWHITE);
            DrawText("This is PNES.", 360, 370, 10, GRAY);
        EndDrawing();
    }
    CloseWindow();

    return 0;
}