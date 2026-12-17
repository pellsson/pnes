#include <raylib.h>
#include <pnes.h>
#include <ppu.h>
#include <graph.h>
#include <recording.h>

#include "session.h"

#include <stdio.h>
#include <stdlib.h>

#ifdef PNES_LNX
#include <sys/time.h>
#include <unistd.h>
#include <pthread.h>

extern __thread pnes_state_t *pnes;

uint64_t get_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000 + (uint64_t)tv.tv_usec / 1000;
}

#define sleep_ms(ms) usleep((useconds_t)(ms) * 1000)
#define PNESEMU_ALIGN64 __attribute__((aligned(64)))
typedef void *(*pt_ep)(void *);

#define create_thread(addr, arg) \
{ \
    pthread_t bleed; \
    pthread_create(&bleed, 0, ((pt_ep)(void *)(addr)), (void *)arg); \
}

#elif defined(PNES_WIN)

typedef void *(*start_addr)(void *);

__declspec(dllimport) uint16_t GetActiveProcessorGroupCount(void);
__declspec(dllimport) uint32_t GetActiveProcessorCount(uint16_t group);
__declspec(dllimport) u64 GetTickCount64(void);
__declspec(dllimport) void *CreateThread(void *, void *, start_addr, void *, void *, void *);
__declspec(dllimport) void Sleep(uint32_t ms);

#define sleep_ms(ms) Sleep((uint32_t)(ms))
#define PNESEMU_ALIGN64 __declspec(align(64))
#define create_thread(addr, arg) CreateThread(0, 0, addr, (void *)arg, 0, 0)
#define get_ms GetTickCount64

#endif

#define BACK_WIDTH      PNES_NES_WIDTH
#define BACK_HEIGHT     PNES_NES_HEIGHT

// A mistake on the command line: said in every build, which pnes_fatal is not.
#define usage_fatal(...) \
    do { \
        fprintf(stderr, __VA_ARGS__); \
        exit(1); \
    } while(0)

static bool gui = false;
static bool emulate = false;
static bool engine_given = false;
static bool step = false;
static bool ffwd = false;

static float win_scale = 2.0f;
static int win_w = PNES_NES_WIDTH * 2;
static int win_h = PNES_NES_HEIGHT * 2;

#define HUD_PANEL_H 150

static const char **replay_paths = NULL;
static int num_replays = 0;
static bool replay_repeat = false;

typedef struct console
{
    pnes_state_t *inst;
    pnes_recording_t *rec;
    const char *name;
    u32 *back;
    Texture2D texture;
    session_t session;
}
console_t;

static console_t *consoles = NULL;
static int num_consoles = 0;

// --diff: the places where two movies differ, played one after the other.
typedef struct diff_hunk
{
    u32 from[2];    // the first frame that differs, in each movie
    u32 to[2];      // the first frame after it
}
diff_hunk_t;

typedef enum diff_state
{
    DIFF_WAIT,      // where a diff starts: waiting for Space
    DIFF_PLAY,
    DIFF_OVER       // the last one has played
}
diff_state_t;

// What plays for a diff, and for the ending after the last one. All of them are found and reached once,
// before the window opens: going to one is loading its two states.
typedef struct diff_view
{
    u32 start[2];           // where each movie is when it starts to play,
    u32 end[2];             // and where it stops
    session_mark_t mark[2]; // the frame before the start, kept to be there at once
}
diff_view_t;

static bool diff_mode = false;
static double diff_seconds = 2.0;
static diff_hunk_t *diffs = NULL;
static int num_diffs = 0;
static diff_view_t *diff_views = NULL;      // one per diff, then the ending
static const diff_view_t *diff_now = NULL;  // the one on screen
static u32 diff_t;                          // frames into it: both consoles follow this one position

// Where console i is `diff_t` frames into what plays. The movie whose side is shorter waits at its end.
static u32 diff_frame(int i)
{
    const u32 f = diff_now->start[i] + diff_t;
    return (f < diff_now->end[i]) ? f : diff_now->end[i];
}

static int grid_cols = 1;
static int grid_rows = 1;

static int dump_frames = 0;
static const char *dump_path = NULL;
static int start_frame = -1;

static const char *resume_path = NULL;
static s64 resume_at = -1;

static const char *session_test_dir = NULL;

static u64 nes_fps = 0;

static void on_frame(pnes_state_t *inst, void *context)
{
    pnes_render_frame(inst, context);
}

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

static void play_frame(u8 pad)
{
    if(diff_mode)
    {
        ++diff_t;
    }
    for(int i = 0; i < num_consoles; ++i)
    {
        if(diff_mode && (consoles[i].session.frame >= diff_frame(i)))
        {
            continue;
        }
        pnes = consoles[i].inst;
        session_run_frame(&consoles[i].session, pad);
    }
    ++nes_fps;
}

// A movie as one value per frame: both controllers and the reset / power command.
static u32 *movie_frames(const pnes_recording_t *rec)
{
    u32 *out = malloc(sizeof(*out) * ((size_t)rec->num_frames + 1));
    if(!out)
    {
        pnes_fatal("Out of memory\n");
    }
    for(u32 f = 0; f < rec->num_frames; ++f)
    {
        u32 v = 0;
        for(int c = 0; c < 2; ++c)
        {
            const pnes_input_stream_t *st = rec->controllers[c];
            if(st && (f < st->num_input_frames))
            {
                v |= (u32)st->input_frame[f] << (8 * c);
            }
        }
        if(rec->commands && (f < rec->commands->num_input_frames))
        {
            v |= (u32)rec->commands->input_frame[f] << 16;
        }
        out[f] = v;
    }
    return out;
}

#define DIFF_MAX_EDITS 2048

typedef struct diff_edit
{
    u32 a, b;       // where the movies are when it happens
    bool insert;    // the second movie has a frame more here; otherwise the first has
}
diff_edit_t;

static void diff_add(u32 a, u32 b, u32 a_end, u32 b_end, u32 merge)
{
    diff_hunk_t *h = num_diffs ? (diffs + num_diffs - 1) : NULL;
    if(h && (a <= (h->to[0] + merge)))
    {
        h->to[0] = a_end;
        h->to[1] = b_end;
        return;
    }
    h = diffs + num_diffs++;
    h->from[0] = a; h->from[1] = b;
    h->to[0] = a_end; h->to[1] = b_end;
}

// The fewest frames to take out of one movie and put into the other to get the other one (Myers' diff),
// so that a movie which only saves a frame somewhere differs there and not from there on. Differences closer
// than `merge` frames count as one. Movies more than DIFF_MAX_EDITS frames apart: the rest is the last one.
static void find_diffs(const u32 *a, int n, const u32 *b, int m, u32 merge)
{
    const int max = DIFF_MAX_EDITS;
    const size_t width = ((size_t)max * 2) + 3;
    int *v = malloc(sizeof(*v) * width);
    int **rows = calloc((size_t)max + 1, sizeof(*rows));
    diff_edit_t *edits = malloc(sizeof(*edits) * (size_t)max);
    int x = 0, y = 0, last = -1;
    bool done = false;

    if(!v || !rows || !edits || (NULL == (diffs = calloc((size_t)max + 1, sizeof(*diffs)))))
    {
        pnes_fatal("Out of memory\n");
    }
    for(size_t i = 0; i < width; ++i)
    {
        v[i] = -1;
    }
    #define V(k) v[(k) + max + 1]

    // V(k) after round d: how far into the first movie d edits get on diagonal k (x - y), -1 if not at all.
    for(int d = 0; (d <= max) && !done; ++d)
    {
        for(int k = -d; (k <= d) && !done; k += 2)
        {
            if(d > 0)
            {
                const int xd = (k < d) ? V(k + 1) : -1;
                const int xr = (k > -d) ? V(k - 1) : -1;
                const bool down = (xd >= 0) && ((xd - k) <= m);
                const bool right = (xr >= 0) && (xr < n);
                if(down && (!right || (xr < xd)))
                {
                    x = xd;
                }
                else if(right)
                {
                    x = xr + 1;
                }
                else
                {
                    V(k) = -1;
                    continue;
                }
            }
            y = x - k;
            while((x < n) && (y < m) && (a[x] == b[y]))
            {
                ++x;
                ++y;
            }
            V(k) = x;
            done = (x >= n) && (y >= m);
        }

        if(NULL == (rows[d] = malloc(sizeof(int) * (((size_t)d * 2) + 1))))
        {
            pnes_fatal("Out of memory\n");
        }
        memcpy(rows[d], &V(-d), sizeof(int) * (((size_t)d * 2) + 1));
        last = d;
    }

    if(!done)
    {
        // Too far apart: go on from the furthest point reached.
        int best = -1;
        for(int k = -max; k <= max; k += 2)
        {
            const int xk = rows[max][k + max];
            if((xk >= 0) && ((xk + (xk - k)) > best))
            {
                best = xk + (xk - k);
                x = xk;
                y = xk - k;
            }
        }
    }
    const int end_x = x, end_y = y;

    // Back along the path: round d came from a neighbouring diagonal of round d - 1.
    for(int d = last; d > 0; --d)
    {
        const int k = x - y;
        const int *prev = rows[d - 1];
        #define P(kk) ((((kk) < -(d - 1)) || ((kk) > (d - 1))) ? -1 : prev[(kk) + d - 1])
        const int xd = (k < d) ? P(k + 1) : -1;
        const int xr = (k > -d) ? P(k - 1) : -1;
        const bool down = (xd >= 0) && ((xd - k) <= m);
        const bool right = (xr >= 0) && (xr < n);
        #undef P
        if(down && (!right || (xr < xd)))
        {
            x = xd;
            y = xd - (k + 1);
            edits[d - 1] = (diff_edit_t){ (u32)x, (u32)y, true };
        }
        else
        {
            x = xr;
            y = xr - (k - 1);
            edits[d - 1] = (diff_edit_t){ (u32)x, (u32)y, false };
        }
    }
    #undef V

    num_diffs = 0;
    for(int i = 0; i < last; ++i)
    {
        const diff_edit_t *e = edits + i;
        diff_add(e->a, e->b, e->a + (e->insert ? 0 : 1), e->b + (e->insert ? 1 : 0), merge);
    }
    if(!done && ((end_x < n) || (end_y < m)))
    {
        diff_add((u32)end_x, (u32)end_y, (u32)n, (u32)m, merge);
    }

    for(int d = 0; d <= last; ++d)
    {
        free(rows[d]);
    }
    free(rows);
    free(edits);
    free(v);
}

// A diff: the same stretch before it on both movies, so they start in step, and as long after it.
static void diff_window(const diff_hunk_t *h, diff_view_t *v)
{
    const u32 around = (u32)((diff_seconds * 60.0) + 0.5);
    u32 back = around;
    for(int i = 0; i < 2; ++i)
    {
        if(h->from[i] < back)
        {
            back = h->from[i];
        }
    }
    for(int i = 0; i < 2; ++i)
    {
        const u32 frames = consoles[i].rec->num_frames;
        v->start[i] = h->from[i] - back;
        v->end[i] = ((h->to[i] + around) < frames) ? (h->to[i] + around) : frames;
    }
}

// The ending: both movies from the same frame, twice the time before the shorter one ends, and not in step:
// the faster movie is ahead and gets there first. They stop a while after the longer one has ended.
static void diff_ending(diff_view_t *v)
{
    const u32 around = (u32)((diff_seconds * 60.0) + 0.5);
    const u32 a = consoles[0].rec->num_frames, b = consoles[1].rec->num_frames;
    const u32 first = (a < b) ? a : b, last = (a < b) ? b : a;
    for(int i = 0; i < 2; ++i)
    {
        v->start[i] = (first > (2 * around)) ? (first - (2 * around)) : 0;
        v->end[i] = last + around;
    }
}

// Runs both movies once, on the JIT and without drawing, and keeps the state in front of every diff and of
// the ending. A whole movie is a fraction of a second.
static void diff_prepare(void)
{
    const int count = num_diffs + 1;
    int *order = malloc(sizeof(*order) * (size_t)count);

    if(!order || (NULL == (diff_views = calloc((size_t)count, sizeof(*diff_views)))))
    {
        pnes_fatal("Out of memory\n");
    }
    for(int k = 0; k < num_diffs; ++k)
    {
        diff_window(diffs + k, diff_views + k);
    }
    diff_ending(diff_views + num_diffs);

    for(int i = 0; i < 2; ++i)
    {
        console_t *c = consoles + i;
        pnes = c->inst;

        // In the order this movie comes to them: the ending may start before the last diffs.
        for(int k = 0; k < count; ++k)
        {
            int at = k;
            for(; (at > 0) && (diff_views[order[at - 1]].start[i] > diff_views[k].start[i]); --at)
            {
                order[at] = order[at - 1];
            }
            order[at] = k;
        }

        pnes_set_end_of_frame_callback(NULL, NULL);
        for(int k = 0; k < count; ++k)
        {
            diff_view_t *v = diff_views + order[k];
            session_skip_to(&c->session, v->start[i] ? (v->start[i] - 1) : 0);
            if(!session_mark(&c->session, v->mark + i))
            {
                pnes_fatal("Out of memory for the state of diff %d\n", order[k] + 1);
            }
        }
        pnes_set_end_of_frame_callback(on_frame, c->back);
    }
    free(order);
}

// Back to an earlier frame of a movie, with the picture of that frame.
static void diff_back(console_t *c, u32 frame)
{
    pnes = c->inst;
    if(!session_rewind(&c->session, frame))
    {
        pnes_fatal("Unable to go back to frame %u of %s\n", frame, c->name);
    }
    if(0 == frame)
    {
        memset(c->back, 0, BACK_WIDTH * BACK_HEIGHT * sizeof(*c->back)); // nothing has been drawn yet there
    }
}

// Both movies `frames` back, together: to the start of the diff at most.
static void diff_rewind(u32 frames)
{
    diff_t = (diff_t > frames) ? (diff_t - frames) : 0;
    for(int i = 0; i < 2; ++i)
    {
        if(consoles[i].session.frame > diff_frame(i))
        {
            diff_back(consoles + i, diff_frame(i));
        }
    }
}

// To diff `at`, or with num_diffs to the ending: the two kept states, and the one frame up to the start for
// its picture.
static void diff_goto(int at)
{
    diff_now = diff_views + at;
    diff_t = 0;
    for(int i = 0; i < 2; ++i)
    {
        console_t *c = consoles + i;
        pnes = c->inst;
        if(!session_goto_mark(&c->session, diff_now->mark + i))
        {
            pnes_fatal("Unable to go to frame %u of %s\n", diff_now->start[i], c->name);
        }
        memset(c->back, 0, BACK_WIDTH * BACK_HEIGHT * sizeof(*c->back)); // at frame 0 nothing has been drawn
        session_skip_to(&c->session, diff_now->start[i]);
    }
}

static bool diff_played(void)
{
    for(int i = 0; i < 2; ++i)
    {
        if(consoles[i].session.frame < diff_now->end[i])
        {
            return false;
        }
    }
    return true;
}

static u8 read_pad(void)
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
    return pad;
}

static bool key_repeats(int key, u64 now, u64 *next)
{
    if(IsKeyPressed(key))
    {
        *next = now + 300;
        return true;
    }
    if(IsKeyDown(key) && (now >= *next))
    {
        *next = now + 16;
        return true;
    }
    return false;
}

static void run_pnes(void)
{
    uint64_t next_fps = get_ms();
    char fps_text[128] = {0};
    double time_acc = 0.0;
    double last_time_at = (double)next_fps;
    const double frame_time = (1000.0 / 60.0);
    const bool live = (0 == num_replays);
    bool paused = false;
    input_lock_t lock = {0};
    u64 step_next = 0, rewind_next = 0, erase_next = 0;

    char message[96] = {0};
    u64 message_until = 0;

    bool naming = false;
    bool name_wait = false; // until the B that opened the box is let go
    char name[80] = {0};
    int name_len = 0;

    diff_state_t diff_state = DIFF_WAIT;
    int diff_at = 0;

    if(diff_mode)
    {
        diff_goto(0);
    }

    SetExitKey(KEY_NULL); // Esc clears the input, it does not close the window

    for(;;)
    {
        if(WindowShouldClose())
        {
            printf("Window was closed... exiting.\n");
            break;
        }

        const u64 now = get_ms();
        const bool shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
        const u8 held = (live && !naming) ? read_pad() : 0;
        bool do_step = false;
        bool rewinding = false;
        bool diff_space = false; // Space was for the diff, not for pausing

        if(diff_mode && (IsKeyPressed(KEY_N) || IsKeyPressed(KEY_B)))
        {
            // To the next or the previous one, around the ring of the diffs and the end.
            const int count = num_diffs + 1;
            if(IsKeyPressed(KEY_N))
            {
                diff_at = (diff_at >= count) ? 0 : ((diff_at + 1) % count);
            }
            else
            {
                diff_at = (diff_at >= count) ? (count - 1) : ((diff_at + count - 1) % count);
            }
            diff_goto(diff_at);
            diff_state = DIFF_WAIT;
            paused = false;
        }

        if(diff_mode && (DIFF_PLAY != diff_state) && IsKeyPressed(KEY_SPACE))
        {
            if(DIFF_OVER == diff_state)
            {
                diff_at = 0;
                diff_goto(0);
                diff_state = DIFF_WAIT;
            }
            else
            {
                diff_state = DIFF_PLAY;
                paused = false;
            }
            diff_space = true;
        }
        const bool diff_hold = diff_mode && (DIFF_PLAY != diff_state); // nothing plays, nothing rewinds

        if(naming)
        {
            name_wait = name_wait && IsKeyDown(KEY_B);
            for(int ch = GetCharPressed(); ch; ch = GetCharPressed())
            {
                if(!name_wait && (ch >= 0x20) && (ch < 0x7F) && (name_len < (int)sizeof(name) - 1))
                {
                    name[name_len++] = (char)ch;
                    name[name_len] = 0;
                }
            }
            if(key_repeats(KEY_BACKSPACE, now, &erase_next) && name_len)
            {
                name[--name_len] = 0;
            }

            if(IsKeyPressed(KEY_ENTER))
            {
                pnes = consoles[0].inst;
                const int id = session_bookmark(&consoles[0].session, name);
                if(id > 0)
                {
                    snprintf(message, sizeof(message), "Bookmark %d at frame %u", id, consoles[0].session.frame);
                }
                else
                {
                    snprintf(message, sizeof(message), "Unable to write the bookmark");
                }
                message_until = now + 2000;
                naming = false;
            }
            else if(IsKeyPressed(KEY_ESCAPE))
            {
                naming = false;
            }
        }
        else
        {
            if(IsKeyPressed(KEY_SPACE) && !diff_space && !diff_hold)
            {
                paused = !paused;
                lock = (input_lock_t){0};
            }

            for(int slot = 1; slot <= SESSION_SLOTS; ++slot)
            {
                if(!IsKeyPressed(KEY_F1 + slot - 1))
                {
                    continue;
                }
                if(diff_mode)
                {
                    // A save state would take the movies out of step with the diff.
                    snprintf(message, sizeof(message), "No save states in a diff");
                    message_until = now + 2000;
                    continue;
                }

                bool ok = true;
                for(int i = 0; i < num_consoles; ++i)
                {
                    pnes = consoles[i].inst;
                    ok = (shift ? session_save_slot(&consoles[i].session, slot) : session_load_slot(&consoles[i].session, slot)) && ok;
                }
                snprintf(message, sizeof(message), shift ? (ok ? "Saved slot %d" : "Unable to save slot %d") : (ok ? "Loaded slot %d" : "Slot %d is empty"), slot);
                message_until = now + 2000;
            }

            rewinding = !diff_hold && consoles[0].session.can_rewind && IsKeyDown(KEY_COMMA);
            if(!diff_hold && key_repeats(KEY_COMMA, now, &rewind_next))
            {
                const u32 back = shift ? 60 : 1;
                for(int i = 0; !diff_mode && (i < num_consoles); ++i)
                {
                    session_t *se = &consoles[i].session;
                    pnes = consoles[i].inst;
                    session_rewind(se, (se->frame > back) ? (se->frame - back) : 0);
                }
                if(diff_mode)
                {
                    diff_rewind(back);
                }
            }

            if(paused)
            {
                if(live)
                {
                    input_lock_poll(&lock, held);
                    if(IsKeyPressed(KEY_ESCAPE))
                    {
                        input_lock_clear(&lock, held);
                    }
                }
                do_step = key_repeats(KEY_PERIOD, now, &step_next);
            }

            if(live && IsKeyPressed(KEY_B))
            {
                naming = true;
                name_wait = true;
                name[0] = 0;
                name_len = 0;
                while(GetCharPressed())
                {
                }
            }
        }

        u32 frames_to_run = 0;
        if(naming || rewinding || paused || diff_hold)
        {
            if(do_step && !naming && !rewinding && !diff_hold)
            {
                play_frame(input_lock_take(&lock));
            }
            last_time_at = (double)now; // don't accumulate a catch-up burst
            time_acc = 0.0;
            sleep_ms(1);
        }
        else if(IsKeyDown(KEY_F))
        {
            do
            {
                play_frame(held);
            }
            while(get_ms() - now < 12);
            last_time_at = (double)get_ms();
            time_acc = 0.0;
        }
        else if(emulate && !ffwd)
        {
            time_acc += (double)now - last_time_at;
            last_time_at = (double)now;
            while(time_acc >= frame_time)
            {
                ++frames_to_run;
                time_acc -= frame_time;
            }
            if(frames_to_run > 4)
            {
                frames_to_run = 4; // after a stall: do not run what was missed
                time_acc = 0.0;
            }
            if(0 == frames_to_run)
            {
                sleep_ms(1);
            }
        }
        else
        {
            frames_to_run = 1;
        }

        for(u32 f = 0; f < frames_to_run; ++f)
        {
            play_frame(held);
        }

        if(diff_mode && (DIFF_PLAY == diff_state) && diff_played())
        {
            if(++diff_at <= num_diffs)
            {
                diff_goto(diff_at);
                diff_state = DIFF_WAIT;
            }
            else
            {
                diff_state = DIFF_OVER;
            }
        }

        BeginDrawing();
        ClearBackground(BLACK);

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

            const int fs = 20, lh = 22, hx = px + 10, hy = py + win_h + 8;
            char frame_text[64], lag_text[64], input_text[32];
            const char *lines[8];
            Color colors[8];
            int n = 0;

            if(num_consoles > 1)
            {
                const bool differs = 0 != memcmp(c->back, consoles[0].back, BACK_WIDTH * BACK_HEIGHT * sizeof(*c->back));
                lines[n] = c->name; colors[n++] = differs ? RED : WHITE;
            }

            // replay_frame matches FCEUX's currFrameCounter.
            snprintf(frame_text, sizeof(frame_text), "Frame: %u%s",
                live ? c->session.frame : s->replay_frame, rewinding ? "  REWIND" : (paused ? "  PAUSED" : ""));
            snprintf(lag_text, sizeof(lag_text), "Lag: %u", s->lag_frames);

            lines[n] = frame_text; colors[n++] = (rewinding || paused) ? RED : YELLOW;
            lines[n] = fps_text;   colors[n++] = GREEN;
            lines[n] = lag_text;   colors[n++] = ORANGE;

            if(live && paused)
            {
                memcpy(input_text, "Next: ", 6);
                pnes_recording_buttons(input_text + 6, lock.locked);
            }
            else
            {
                pnes_recording_buttons(input_text, s->pad_input_0);
            }
            lines[n] = input_text; colors[n++] = SKYBLUE;

            if(now < message_until)
            {
                lines[n] = message; colors[n++] = WHITE;
            }

            DrawRectangle(px, py + win_h, win_w, HUD_PANEL_H, BLACK);
            BeginScissorMode(px, py + win_h, win_w, HUD_PANEL_H);
            for(int i = 0; i < n; ++i)
            {
                DrawText(lines[i], hx, hy + i * lh, fs, colors[i]);
            }
            EndScissorMode();
        }

        if(diff_hold)
        {
            char title[64];
            const char *below = "Press space to play.";
            const int width = grid_cols * win_w, height = 88, top = (win_h - height) / 2, edge = 16;
            Color tint = YELLOW;

            snprintf(title, sizeof(title), "Playing diff #%d", diff_at + 1);
            if(DIFF_OVER == diff_state)
            {
                snprintf(title, sizeof(title), "That was all.");
                below = "Press space to start over.";
            }
            else if(diff_at >= num_diffs)
            {
                snprintf(title, sizeof(title), "Playing the end");
                below = "Unsynchronized ending. Press space to play.";
                tint = GREEN;
            }
            DrawRectangle(0, top, width, height, (Color){ 0, 0, 0, 230 });
            DrawRectangleLines(0, top, width, height, tint);
            DrawText(title, (width - MeasureText(title, 30)) / 2, top + 12, 30, WHITE);
            DrawText(below, (width - MeasureText(below, 20)) / 2, top + 54, 20, tint);

            // Previous on the left, next on the right, half way up.
            DrawText("B: previous", edge, top + ((height - 16) / 2), 16, GRAY);
            DrawText("N: next", width - edge - MeasureText("N: next", 16), top + ((height - 16) / 2), 16, GRAY);
        }

        if(naming)
        {
            char box[160];
            snprintf(box, sizeof(box), "Bookmark at frame %u: %s%s", consoles[0].session.frame, name, ((now / 400) & 1) ? "_" : "");
            DrawRectangle(0, win_h - 64, win_w, 64, (Color){ 0, 0, 0, 230 });
            DrawRectangleLines(0, win_h - 64, win_w, 64, YELLOW);
            DrawText(box, 10, win_h - 56, 20, WHITE);
            DrawText("Enter saves it, Esc does not", 10, win_h - 28, 20, GRAY);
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

static u8 test_pad(u32 frame)
{
    if((frame % 90) < 6)
    {
        return 0x08;
    }
    u32 r = (frame / 7) * 2654435761u;
    r ^= r >> 13;
    return (u8)(((r & 7) ? 0x80 : 0x40) | ((r & 0x30) ? 0 : 0x01) | ((r & 0x40) ? 0x02 : 0));
}

static bool test_same(const char *what, const pnes_snapshot_t *want, u32 want_lag, u32 want_frame, const session_t *se)
{
    pnes_snapshot_t *have = pnes_snapshot_create();
    pnes_snapshot_save(have);
    const pnes_state_t *w = (const pnes_state_t *)(const void *)want->data;
    const bool exact = (0 == memcmp(have->data, want->data, want->size));
    const bool ram = (0 == memcmp(pnes->ram, w->ram, sizeof(pnes->ram))) && (0 == memcmp(pnes->ex_ram, w->ex_ram, sizeof(pnes->ex_ram)));
    const bool ok = (emulate ? exact : ram) && (pnes->lag_frames == want_lag) && (se->frame == want_frame);
    free(have);
    printf("%s: %s%s\n", ok ? "ok  " : "FAIL", what, (ok && !exact) ? " (memory only)" : "");
    return ok;
}

static int run_session_test(const char *rom, const char *dir)
{
    static session_t se, again;
    const u32 mark = 463, end = 600;
    bool ok = true;

    session_dir = dir;
    pnes = NULL;
    if(!pnes_initialize(NULL, NULL) || !pnes_load_rom(rom))
    {
        printf("Unable to initialize / load rom: %s\n", rom);
        return 1;
    }
    if(!emulate)
    {
        pnes_jit_set_exact_timing(true);
    }
    if(!session_init(&se, true, emulate))
    {
        printf("Unable to start a session\n");
        return 1;
    }

    input_lock_t lock = {0};
    input_lock_poll(&lock, 0x80);
    input_lock_poll(&lock, 0x01);
    bool lock_ok = (0x81 == lock.locked);
    input_lock_clear(&lock, 0x01);
    input_lock_poll(&lock, 0x01);
    lock_ok = lock_ok && (0 == lock.locked);
    input_lock_poll(&lock, 0x00);
    input_lock_poll(&lock, 0x41);
    lock_ok = lock_ok && (0x41 == lock.locked) && (0x41 == input_lock_take(&lock)) && (0 == lock.locked);
    input_lock_poll(&lock, 0x40);
    lock_ok = lock_ok && (0x40 == lock.locked);
    printf("%s: input lock\n", lock_ok ? "ok  " : "FAIL");
    ok = ok && lock_ok;

    pnes_snapshot_t *ref = pnes_snapshot_create();
    u32 ref_lag = 0;
    for(u32 f = 0; f < end; ++f)
    {
        if(mark == f)
        {
            pnes_snapshot_save(ref);
            ref_lag = pnes->lag_frames;
        }
        session_run_frame(&se, test_pad(f));
    }

    ok = session_rewind(&se, mark) && test_same("rewind 137 frames", ref, ref_lag, mark, &se) && ok;
    ok = session_rewind(&se, mark - 1) && ok;
    session_run_frame(&se, test_pad(mark - 1));
    ok = test_same("back one frame and forward again", ref, ref_lag, mark, &se) && ok;
    ok = !session_rewind(&se, mark) && ok;

    ok = session_save_slot(&se, 1) && ok;
    for(u32 f = mark; f < (mark + 100); ++f)
    {
        session_run_frame(&se, (u8)(test_pad(f) ^ 0xC1));
    }
    ok = session_load_slot(&se, 1) && test_same("save state", ref, ref_lag, mark, &se) && ok;
    ok = session_rewind(&se, 200) && session_load_slot(&se, 1) && test_same("save state from further back", ref, ref_lag, mark, &se) && ok;
    ok = !session_load_slot(&se, 2) && ok;

    const int id = session_bookmark(&se, "self test \"with quotes\"");
    char movie[600];
    snprintf(movie, sizeof(movie), "%s/%s-bm-%d.fm2", dir, se.rom_id, id);
    pnes_recording_t *rec = (id > 0) ? pnes_recording_load(movie) : NULL;
    const bool movie_ok = rec && (mark == rec->num_frames) && rec->controllers[0] && (0 == memcmp(rec->controllers[0]->input_frame, se.log, mark));
    printf("%s: bookmark %d is the movie so far\n", movie_ok ? "ok  " : "FAIL", id);
    ok = ok && movie_ok;

    printf("bookmark %d frame %u ram ", id, se.frame);
    for(u32 i = 0; i < 0x800; ++i)
    {
        printf("%02x", pnes->ram[i]);
    }
    printf("\n");

    pnes_power_on();
    pnes->lag_frames = 0;
    if(!session_init(&again, true, emulate))
    {
        printf("Unable to start a second session\n");
        return 1;
    }
    ok = session_load_slot(&again, 1) && test_same("save state file", ref, ref_lag, mark, &again) && ok;
    ok = !session_rewind(&again, mark - 10) && ok;
    session_run_frame(&again, 0);
    ok = session_rewind(&again, mark) && test_same("rewind to a loaded save state", ref, ref_lag, mark, &again) && ok;

    again.slots[0].stale = true;
    memset(again.slots[0].snap->data, 0xEE, again.slots[0].snap->size);
    ok = session_load_slot(&again, 1) && test_same("save state rebuilt from its inputs", ref, ref_lag, mark, &again) && ok;

    printf(ok ? "=== SESSION TEST PASSED ===\n" : "=== SESSION TEST FAILED ===\n");
    return ok ? 0 : 1;
}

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

static void *bench_worker(void *arg)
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
        create_thread(bench_worker, (void *)(uintptr_t)i);
    }
    return ncpus;
}

static void run_bench(const char *rom)
{
    int ncpus = get_num_cpus();

    printf("Bench: %d seconds, %d core%s, %s\n",
           bench_seconds, ncpus, ncpus > 1 ? "s" : "",
           emulate ? "interpreter" : "JIT");
    fflush(stdout);

    ncpus = spawn_workers(rom);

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

    if(NULL == (replay_paths = calloc((size_t)argc, sizeof(*replay_paths))))
    {
        pnes_fatal("Out of memory\n");
    }

    for(int i = 2; i < argc; ++i)
    {
        if((0 == strcmp(argv[i], "--emu")) || (0 == strcmp(argv[i], "--jit")))
        {
            const bool want_emu = ('e' == argv[i][2]);
            if(engine_given && (want_emu != emulate))
            {
                usage_fatal("--emu and --jit: one or the other\n");
            }
            engine_given = true;
            emulate = want_emu;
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
        else if(0 == strcmp(argv[i], "--diff"))
        {
            diff_mode = true;
        }
        else if(0 == strcmp(argv[i], "--diffn"))
        {
            if(i + 1 >= argc)
            {
                usage_fatal("--diffn requires a number of seconds\n");
            }
            diff_seconds = atof(argv[++i]);
            if(diff_seconds < 0.0)
            {
                usage_fatal("--diffn requires a number of seconds, 0 or more\n");
            }
            diff_mode = true;
        }
        else if(0 == strcmp(argv[i], "--bench"))
        {
            if(i + 1 >= argc)
            {
                usage_fatal("--bench requires a number of seconds\n");
            }
            bench_seconds = atoi(argv[++i]);
            if(bench_seconds <= 0)
            {
                usage_fatal("--bench requires a positive number of seconds\n");
            }
        }
        else if(0 == strcmp(argv[i], "--stats"))
        {
            if(i + 1 >= argc)
            {
                usage_fatal("--stats requires a number of frames\n");
            }
            stats_frames = atoi(argv[++i]);
            if(stats_frames <= 0)
            {
                usage_fatal("--stats requires a positive number of frames\n");
            }
        }
        else if(0 == strcmp(argv[i], "--replay"))
        {
            if(i + 1 >= argc)
            {
                usage_fatal("--replay requires a movie file (FM2 or BK2)\n");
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
                usage_fatal("--scale requires a factor\n");
            }
            win_scale = (float)atof(argv[++i]);
            if(win_scale <= 0.0f)
            {
                usage_fatal("--scale requires a positive factor\n");
            }
            win_w = (int)((float)PNES_NES_WIDTH * win_scale);
            win_h = (int)((float)PNES_NES_HEIGHT * win_scale);
        }
        else if(0 == strcmp(argv[i], "--blockmap"))
        {
            if(i + 1 >= argc)
            {
                usage_fatal("--blockmap requires a file name\n");
            }
            blockmap_path = argv[++i];
        }
        else if(0 == strcmp(argv[i], "--graphs"))
        {
            if(i + 2 >= argc)
            {
                usage_fatal("--graphs requires a number of frames and an output directory\n");
            }
            graphs_frames = atoi(argv[++i]);
            graphs_dir = argv[++i];
            if(graphs_frames <= 0)
            {
                usage_fatal("--graphs requires a positive number of frames\n");
            }
        }
        else if(0 == strcmp(argv[i], "--dump-frame"))
        {
            if((i + 2) >= argc)
            {
                usage_fatal("--dump-frame requires a frame count and a file\n");
            }
            dump_frames = atoi(argv[++i]);
            dump_path = argv[++i];
        }
        else if(0 == strcmp(argv[i], "--resume"))
        {
            if((i + 1) >= argc)
            {
                usage_fatal("--resume requires a movie file (FM2 or BK2)\n");
            }
            resume_path = argv[++i];
        }
        else if(0 == strcmp(argv[i], "--at"))
        {
            if((i + 1) >= argc)
            {
                usage_fatal("--at requires a frame number\n");
            }
            resume_at = atoi(argv[++i]);
        }
        else if(0 == strcmp(argv[i], "--session-test"))
        {
            if((i + 1) >= argc)
            {
                usage_fatal("--session-test requires a directory for its files\n");
            }
            session_test_dir = argv[++i];
        }
        else if(0 == strcmp(argv[i], "--start"))
        {
            if((i + 1) >= argc)
            {
                usage_fatal("--start requires a frame number\n");
            }
            start_frame = atoi(argv[++i]);
        }
        else
        {
            usage_fatal("No idea what '%s' does...?\n", argv[i]);
        }
    }

    const char *rom = argv[1];

    // No engine named: the interpreter, the exact one. What measures the JIT runs the JIT.
    if(!engine_given)
    {
        emulate = !((bench_seconds > 0) || (stats_frames > 0) || blockmap_path || graphs_dir);
    }

    if((num_replays > 1) && ((stats_frames > 0) || (bench_seconds > 0) || blockmap_path || graphs_dir))
    {
        usage_fatal("Several --replay run side by side: not with --stats, --bench, --blockmap or --graphs\n");
    }

    if(diff_mode)
    {
        if((2 != num_replays) || replay_repeat || dump_path || session_test_dir || step)
        {
            usage_fatal("--diff plays the differences of exactly two --replay in the window: not with --repeat, --dump-frame, --step or --session-test\n");
        }
        gui = true;
    }

    if(resume_path && (!gui || num_replays))
    {
        usage_fatal("--resume is for the keyboard console: with --gui, without --replay\n");
    }

    if(session_test_dir)
    {
        return run_session_test(rom, session_test_dir);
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

    if(diff_mode)
    {
        const pnes_recording_t *ra = consoles[0].rec, *rb = consoles[1].rec;
        const u32 around = (u32)((diff_seconds * 60.0) + 0.5);
        u32 *a = movie_frames(ra), *b = movie_frames(rb);

        // Differences that would show in each other's stretch are one difference.
        find_diffs(a, (int)ra->num_frames, b, (int)rb->num_frames, (around > 30) ? around : 30);
        free(a);
        free(b);

        if(0 == num_diffs)
        {
            printf("%s and %s are the same: %u frames\n", consoles[0].name, consoles[1].name, ra->num_frames);
            return 0;
        }
        printf("%d difference%s between %s (%u frames) and %s (%u frames):\n", num_diffs, (1 == num_diffs) ? "" : "s",
               consoles[0].name, ra->num_frames, consoles[1].name, rb->num_frames);
        for(int i = 0; i < num_diffs; ++i)
        {
            const diff_hunk_t *h = diffs + i;
            printf("  #%d: frames %u-%u (%u) against frames %u-%u (%u)\n", i + 1, h->from[0], h->to[0], h->to[0] - h->from[0],
                   h->from[1], h->to[1], h->to[1] - h->from[1]);
        }
        {
            const u32 first = (ra->num_frames < rb->num_frames) ? ra->num_frames : rb->num_frames;
            printf("  end: both from frame %u, not in step\n", (first > (2 * around)) ? (first - (2 * around)) : 0);
        }
        fflush(stdout);
    }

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
        }
    }
    else
    {
        enable_rendering();

        for(int i = 0; i < num_consoles; ++i)
        {
            pnes = consoles[i].inst;
            if(!num_replays && !emulate)
            {
                pnes_jit_set_exact_timing(true);
            }
            if(!session_init(&consoles[i].session, 0 == num_replays, emulate))
            {
                pnes_fatal("Out of memory for the session of console %d\n", i);
            }
            consoles[i].session.can_rewind = !replay_repeat;
        }

        if(diff_mode)
        {
            diff_prepare();
        }

        if(resume_path && !session_resume(&consoles[0].session, resume_path, resume_at))
        {
            printf("Unable to resume from %s (a movie of this ROM, one controller, no resets)\n", resume_path);
            return 1;
        }

        InitWindow(grid_cols * win_w, grid_rows * (win_h + HUD_PANEL_H), "PNESEMU");

        for(int i = 0; i < num_consoles; ++i)
        {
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


