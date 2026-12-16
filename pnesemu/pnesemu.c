#include <raylib.h>
#include <pnes.h>
#include <ppu.h>
#include <graph.h>
#include <recording.h>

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

// --replay <file>: play back a movie (FM2 or BK2). Runs under whatever mode the other flags select.
// Given several times, every movie gets a console of its own and they run side by side.
static const char **replay_paths = NULL;
static int num_replays = 0;
// --repeat: when the movie ends, restart the console (per the movie) and play it again.
static bool replay_repeat = false;

//
// The consoles of the main thread: one per --replay, or a single one on the keyboard. They take
// turns on this thread, a frame each, so they are always on the same frame. `pnes` points at
// the one whose turn it is.
//
typedef struct console
{
    pnes_state_t *inst;
    pnes_recording_t *rec;      // NULL: the keyboard plays
    const char *name;           // the movie's file name
    u32 *back;                  // its picture (BACK_WIDTH * BACK_HEIGHT), NULL while nothing draws
    Texture2D texture;
    pnes_snapshot_t *snap;      // F1 save state, NULL until the first save
    u32 snap_replay_frame;
}
console_t;

static console_t *consoles = NULL;
static int num_consoles = 0;

// The window (and a --dump-frame picture) is a grid of consoles, grid_cols to a row.
static int grid_cols = 1;
static int grid_rows = 1;

// --dump-frame <n> <file>: run n frames headless and write the last rendered one as a PPM.
// --start <frame>: hold Start for 8 frames from there (headless runs).
static int dump_frames = 0;
static const char *dump_path = NULL;
static int start_frame = -1;

static u64 nes_fps = 0;

static void on_frame(pnes_state_t *inst, void *context)
{
    pnes_render_frame(inst, context); // the console's picture
}

// Have every console draw its frames, each into a picture of its own.
static void enable_rendering(void)
{
    for(int i = 0; i < num_consoles; ++i)
    {
        console_t *c = consoles + i;
        if(NULL == (c->back = calloc(BACK_WIDTH * BACK_HEIGHT, sizeof(*c->back))))
        {
            pnes_fatal("Out of memory for the picture of console %d\n", i);
        }
        pnes = c->inst;
        pnes_set_end_of_frame_callback(on_frame, c->back);
    }
}

// One frame on every console.
static void run_frame(void)
{
    for(int i = 0; i < num_consoles; ++i)
    {
        pnes = consoles[i].inst;
        if(emulate)
        {
            pnes_emu_run_frame();
        }
        else
        {
            pnes_jit_run_frame();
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

        // Shift+F1 saves the single snapshot of every console, F1 restores it. replay_frame
        // lives outside the snapshot, so it is stashed alongside to keep replay in sync
        // across a load.
        if(IsKeyPressed(KEY_F1))
        {
            const bool save = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
            for(int i = 0; i < num_consoles; ++i)
            {
                console_t *c = consoles + i;
                pnes = c->inst;
                if(save)
                {
                    if(!c->snap)
                    {
                        c->snap = pnes_snapshot_create();
                    }
                    if(c->snap)
                    {
                        pnes_snapshot_save(c->snap);
                        c->snap_replay_frame = pnes->replay_frame;
                    }
                }
                else if(c->snap)
                {
                    pnes_snapshot_load(c->snap);
                    pnes->replay_frame = c->snap_replay_frame;
                }
            }
        }

        // TEMP TEST: F4/F3 nudge the replay cursor by +/-1 to check the "input is one frame
        // late" theory. Remove after testing.
        for(int i = 0; i < num_consoles; ++i)
        {
            pnes_state_t *s = consoles[i].inst;
            if(IsKeyPressed(KEY_F4))
            {
                s->replay_frame++;
            }
            if(IsKeyPressed(KEY_F3) && s->replay_frame > 0)
            {
                s->replay_frame--;
            }
        }

        if(!num_replays) // during replay the start-of-frame callback drives input.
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
        // Holding F fast-forwards whatever mode was started: frames are run for most of a
        // display frame's time before each draw, so it is fast even when the swap waits for vsync.
        const bool hold_ffwd = IsKeyDown(KEY_F);
        u32 frames_to_run;
        if(paused)
        {
            frames_to_run = do_step ? 1 : 0;
            last_time_at = (double)now; // don't accumulate a catch-up burst while paused
        }
        else if(hold_ffwd)
        {
            frames_to_run = 0;
            do
            {
                run_frame();
                ++nes_fps;
                ++ui_frame;
            }
            while(get_ms() - now < 12);
            last_time_at = (double)get_ms(); // no catch-up burst on release
            time_acc = 0.0;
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
            run_frame();
            ++nes_fps;
            ++ui_frame;
        }

        BeginDrawing();
        ClearBackground(BLACK); // a grid may have empty cells

        for(int ci = 0; ci < num_consoles; ++ci)
        {
            console_t *c = consoles + ci;
            const pnes_state_t *s = c->inst;
            const int px = (ci % grid_cols) * win_w;
            const int py = (ci / grid_cols) * (win_h + HUD_PANEL_H);

            UpdateTexture(c->texture, c->back);

            DrawTexturePro(c->texture,
                (Rectangle){ 0.0f, 0.0f, (float)c->texture.width, (float)c->texture.height },
                (Rectangle){ (float)px, (float)py, (float)win_w, (float)win_h },
                (Vector2){ 0.0f, 0.0f },
                0.0f,
                WHITE);

            // Stats panel: a fixed-height black frame below the game (never over it). Lines are
            // a uniform size. During replay, Input is the controller-0 state at the current
            // cursor read live from the recording (FM2 style RLDUTSBA), so F3/F4 update it at once.
            const int fs = 20, lh = 22, hx = px + 10, hy = py + win_h + 8;
            char frame_text[64], lag_text[64], input_text[16];
            const char *lines[8];
            Color colors[8];
            int n = 0;

            if(num_consoles > 1)
            {
                // Which movie this is, red while its picture is not the first console's.
                const bool differs = 0 != memcmp(c->back, consoles[0].back, BACK_WIDTH * BACK_HEIGHT * sizeof(*c->back));
                lines[n] = c->name; colors[n++] = differs ? RED : WHITE;
            }

            // replay_frame matches FCEUX's currFrameCounter exactly: both are incremented
            // when the frame's input is applied (before the frame renders), so no offset.
            snprintf(frame_text, sizeof(frame_text), "Frame: %llu",
                num_replays ? (unsigned long long)s->replay_frame : (unsigned long long)ui_frame);
            snprintf(lag_text, sizeof(lag_text), "Lag: %u", s->lag_frames);

            lines[n] = frame_text; colors[n++] = YELLOW;
            lines[n] = fps_text;   colors[n++] = GREEN;
            lines[n] = lag_text;   colors[n++] = ORANGE;

            if(num_replays)
            {
                // The input applied for the frame being drawn (matches FCEUX's
                // cur_input_display: records[currFrameCounter-1] at draw time).
                const u8 pad = s->pad_input_0;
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

            DrawRectangle(px, py + win_h, win_w, HUD_PANEL_H, BLACK);
            BeginScissorMode(px, py + win_h, win_w, HUD_PANEL_H); // a long name stays in its own panel
            for(int i = 0; i < n; ++i)
            {
                DrawText(lines[i], hx, hy + i * lh, fs, colors[i]);
            }
            EndScissorMode();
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
        pnes_set_input(0, ((start_frame >= 0) && (i >= start_frame) && (i < (start_frame + 8))) ? 0x08 : 0x00);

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

    if(num_replays)
    {
        // Each worker replays independently (its own TLS pnes cursor). The recording
        // leaks when the worker exits, which is fine: workers run for the process life.
        pnes_recording_t *rec = pnes_recording_load(replay_paths[0]);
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

    // There are never more movies than arguments.
    if(NULL == (replay_paths = calloc((size_t)argc, sizeof(*replay_paths))))
    {
        pnes_fatal("Out of memory\n");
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
                pnes_fatal("--replay requires a movie file (FM2 or BK2)\n");
            }
            replay_paths[num_replays++] = argv[++i];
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
        else if(0 == strcmp(argv[i], "--dump-frame"))
        {
            if((i + 2) >= argc)
            {
                pnes_fatal("--dump-frame requires a frame count and a file\n");
            }
            dump_frames = atoi(argv[++i]);
            dump_path = argv[++i];
        }
        else if(0 == strcmp(argv[i], "--start"))
        {
            if((i + 1) >= argc)
            {
                pnes_fatal("--start requires a frame number\n");
            }
            start_frame = atoi(argv[++i]);
        }
        else
        {
            pnes_fatal("No idea what '%s' does...?\n", argv[i]);
        }
    }

    const char *rom = argv[1];

    // The workers and the JIT statistics are per thread: they know one console.
    if((num_replays > 1) && ((stats_frames > 0) || (bench_seconds > 0) || gogo || blockmap_path || graphs_dir))
    {
        pnes_fatal("Several --replay run side by side: not with --stats, --bench, --gogo, --blockmap or --graphs\n");
    }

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

    //
    // One console per --replay, or a single one for the keyboard. Side by side up to three,
    // from there a grid that is about as wide as it is high.
    //
    num_consoles = (num_replays > 0) ? num_replays : 1;
    if(NULL == (consoles = calloc((size_t)num_consoles, sizeof(*consoles))))
    {
        pnes_fatal("Out of memory\n");
    }

    grid_cols = (num_consoles <= 3) ? num_consoles : 2;
    while((grid_cols * grid_cols) < num_consoles)
    {
        ++grid_cols;
    }
    grid_rows = (num_consoles + grid_cols - 1) / grid_cols;

    for(int i = 0; i < num_consoles; ++i)
    {
        console_t *c = consoles + i;

        pnes = NULL; // pnes_initialize makes a console and leaves it selected
        if(!pnes_initialize(NULL, NULL))
        {
            printf("Unable to initialize libpnes...\n");
            return 1;
        }
        c->inst = pnes;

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
        // --replay <file>: validate against the loaded ROM, then feed its input each frame.
        //
        if(i < num_replays)
        {
            const char *path = replay_paths[i];
            if(NULL == (c->rec = pnes_recording_load(path)))
            {
                printf("Unable to load replay: %s\n", path);
                return 1;
            }

            c->name = path;
            for(const char *p = path; *p; ++p)
            {
                if(('/' == *p) || ('\\' == *p))
                {
                    c->name = p + 1;
                }
            }

            // A movie only stays in sync on the JIT if its frames take the time the console's do.
            pnes_jit_set_exact_timing(true);
            pnes_play_recording(c->rec);
        }
    }

    if(replay_repeat)
    {
        if(!num_replays)
        {
            pnes_fatal("--repeat is only valid together with --replay\n");
        }

        // Every movie starts over when the longest has ended (a shorter one idles until then),
        // so they stay on the same frame.
        u32 longest = 0;
        for(int i = 0; i < num_consoles; ++i)
        {
            if(consoles[i].rec->num_frames > longest)
            {
                longest = consoles[i].rec->num_frames;
            }
        }
        for(int i = 0; i < num_consoles; ++i)
        {
            consoles[i].rec->num_frames = longest;
            consoles[i].rec->repeat = true;
        }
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

    if(dump_path)
    {
        enable_rendering();
        for(int f = 0; f < dump_frames; ++f)
        {
            pnes_set_input(0, ((start_frame >= 0) && (f >= start_frame) && (f < (start_frame + 8))) ? 0x08 : 0x00);
            run_frame();
        }

        FILE *fp = fopen(dump_path, "wb");
        if(!fp)
        {
            pnes_fatal("Unable to write %s\n", dump_path);
        }

        // The consoles in the grid the window shows them in (an empty cell is black).
        fprintf(fp, "P6\n%d %d\n255\n", grid_cols * BACK_WIDTH, grid_rows * BACK_HEIGHT);
        for(int y = 0; y < (grid_rows * BACK_HEIGHT); ++y)
        {
            for(int x = 0; x < (grid_cols * BACK_WIDTH); ++x)
            {
                const int ci = ((y / BACK_HEIGHT) * grid_cols) + (x / BACK_WIDTH);
                const u32 px = (ci < num_consoles) ? consoles[ci].back[((y % BACK_HEIGHT) * BACK_WIDTH) + (x % BACK_WIDTH)] : 0;
                fwrite(&px, 1, 3, fp); // rgb_u32 is R, G, B, A in memory
            }
        }
        fclose(fp);
        printf("Wrote frame %d to %s\n", dump_frames, dump_path);
        return 0;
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

            run_frame();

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
        enable_rendering();

        InitWindow(grid_cols * win_w, grid_rows * (win_h + HUD_PANEL_H), "PNESEMU");

        for(int i = 0; i < num_consoles; ++i)
        {
            // A view of the console's picture: it stays ours, there is no image to unload.
            const Image image = { (void *)consoles[i].back, BACK_WIDTH, BACK_HEIGHT, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 };
            consoles[i].texture = LoadTextureFromImage(image);
        }

        run_pnes();

        for(int i = 0; i < num_consoles; ++i)
        {
            UnloadTexture(consoles[i].texture);
        }
        CloseWindow();
    }

    return 0;
}


