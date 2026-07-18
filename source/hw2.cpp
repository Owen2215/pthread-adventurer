#include <ctype.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>

/* const numbers define */
#define ROW 17
#define COLUMN 49
#define HORI_LINE '-'
#define VERT_LINE '|'
#define CORNER '+'
#define PLAYER '0'

#define WALL '='
#define SHARD '$'
#define INTERIOR_WIDTH (COLUMN - 2)
#define WALL_COUNT 6
#define SHARD_COUNT 6
#define WALL_LENGTH 15

// track the game states
typedef enum
{
    GAME_PLAYING,
    GAME_WIN,
    GAME_LOSS,
    GAME_QUIT
} GameState;

typedef struct
{
    int row;    /* Actual board row (0-based) */
    int offset; /* Leftmost column within interior (0-based) */
    int direction;
} Wall;

typedef struct
{
    int row;
    int offset;   /* Column within interior (0-based) */
    int direction;
    bool active;
} Shard;

/* global variables */
int player_x;
int player_y;
char map[ROW][COLUMN + 1];

static pthread_mutex_t state_mutex = PTHREAD_MUTEX_INITIALIZER;
static GameState game_state = GAME_PLAYING;
static Wall walls[WALL_COUNT];
static Shard shards[SHARD_COUNT];
static int shards_remaining = SHARD_COUNT;

/* forward declarations */
int kbhit(void);
void map_print(void);
static void render_scene(GameState state_snapshot, int player_row, int player_col,
                         const Wall *walls_snapshot, const Shard *shards_snapshot,
                         int shards_left);

static void *wall_thread(void *arg);
static void *shard_thread(void *arg);
static void *input_thread(void *arg);

static const int wall_rows[WALL_COUNT] = {2, 4, 6, 10, 12, 14};
static const int wall_directions[WALL_COUNT] = {1, -1, 1, -1, 1, -1};
static const int shard_rows[SHARD_COUNT] = {1, 3, 5, 11, 13, 15};

static const useconds_t WALL_MOVE_INTERVAL_USEC = 160000;  /* ~0.16 s */
static const useconds_t SHARD_MOVE_INTERVAL_USEC = 220000; /* ~0.22 s */
static const useconds_t RENDER_INTERVAL_USEC = 20000;       /* 0.02 s = 20 ms */

/* Determine a keyboard is hit or not.
 * If yes, return 1. If not, return 0. */
int kbhit(void)
{
    struct termios oldt, newt;
    int ch;
    int oldf;
    tcgetattr(STDIN_FILENO, &oldt);
    newt = oldt;
    newt.c_lflag &= ~(ICANON | ECHO);
    tcsetattr(STDIN_FILENO, TCSANOW, &newt);
    oldf = fcntl(STDIN_FILENO, F_GETFL, 0);
    fcntl(STDIN_FILENO, F_SETFL, oldf | O_NONBLOCK);
    ch = getchar();
    tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
    fcntl(STDIN_FILENO, F_SETFL, oldf);
    if (ch != EOF)
    {
        ungetc(ch, stdin);
        return 1;
    }
    return 0;
}

/* print the map */
void map_print(void)
{
    printf("\033[H\033[2J"); // clear screen
    for (int i = 0; i <= ROW - 1; i++)
    {
        puts(map[i]);
    }
}

/* utility helpers */
static int random_direction(void)
{
    return (rand() % 2 == 0) ? -1 : 1;
}

static int random_offset(void)
{
    return rand() % INTERIOR_WIDTH;
}

static void initialise_state(void)
{
    game_state = GAME_PLAYING;
    player_x = ROW / 2;
    player_y = COLUMN / 2;
    shards_remaining = SHARD_COUNT;

    for (int i = 0; i < WALL_COUNT; ++i)
    {
        walls[i].row = wall_rows[i];
        walls[i].offset = random_offset();
        walls[i].direction = wall_directions[i];
    }

    for (int i = 0; i < SHARD_COUNT; ++i)
    {
        shards[i].row = shard_rows[i];
        shards[i].offset = random_offset();
        shards[i].direction = random_direction();
        shards[i].active = true;
    }
}

static void clamp_offsets(void)
{
    for (int i = 0; i < WALL_COUNT; ++i)
    {
        walls[i].offset %= INTERIOR_WIDTH;
        if (walls[i].offset < 0)
        {
            walls[i].offset += INTERIOR_WIDTH;
        }
    }
    for (int i = 0; i < SHARD_COUNT; ++i)
    {
        shards[i].offset %= INTERIOR_WIDTH;
        if (shards[i].offset < 0)
        {
            shards[i].offset += INTERIOR_WIDTH;
        }
    }
}

// Check if the player position is within the column of the moving wall
static bool wall_covers_column(const Wall *w, int interior_col)
{
    for (int i = 0; i < WALL_LENGTH; ++i)
    {
        int col = (w->offset + i) % INTERIOR_WIDTH;
        if (col == interior_col) return true; // collided
    }
    return false;
}

static void check_for_collisions_locked(void)
{
    if (game_state != GAME_PLAYING)
    {
        return;
    }

    int player_interior_col = player_y - 1;
    for (int i = 0; i < WALL_COUNT; ++i)
    {
        // check collision with walls
        if (player_x == walls[i].row && wall_covers_column(&walls[i], player_interior_col))
        {
            game_state = GAME_LOSS;
            return;
        }
    }

    // collision with shards
    for (int i = 0; i < SHARD_COUNT; ++i)
    {
        if (!shards[i].active)
        {
            continue;
        }
        if (player_x == shards[i].row)
        {
            int shard_col = ((shards[i].offset % INTERIOR_WIDTH) + INTERIOR_WIDTH) % INTERIOR_WIDTH;
            if (shard_col == player_interior_col)
            {
                shards[i].active = false;
                --shards_remaining;
                if (shards_remaining == 0)
                {
                    game_state = GAME_WIN;
                }
                return;
            }
        }
    }
}

// This build the map and borders using +, - and |
static void init_map_frame(void)
{
    for (int r = 0; r < ROW; ++r)
    {
        for (int c = 0; c < COLUMN; ++c)
        {
            map[r][c] = ' ';
        }
        map[r][COLUMN] = '\0';
    }

    for (int j = 1; j <= COLUMN - 2; ++j)
    {
        map[0][j] = HORI_LINE;
        map[ROW - 1][j] = HORI_LINE;
    }
    for (int i = 1; i <= ROW - 2; ++i)
    {
        map[i][0] = VERT_LINE;
        map[i][COLUMN - 1] = VERT_LINE;
    }
    map[0][0] = CORNER;
    map[0][COLUMN - 1] = CORNER;
    map[ROW - 1][0] = CORNER;
    map[ROW - 1][COLUMN - 1] = CORNER;
}

// Output shards, player and walls onto the map current snapshot
static void render_scene(GameState state_snapshot, int player_row, int player_col,
                         const Wall *walls_snapshot, const Shard *shards_snapshot,
                         int shards_left)
{
    init_map_frame();

    for (int i = 0; i < WALL_COUNT; ++i)
    {
        for (int k = 0; k < WALL_LENGTH; ++k) // Loop over the wall
        {
            int interior_col = (walls_snapshot[i].offset + k) % INTERIOR_WIDTH;
            int actual_col = 1 + interior_col;
            if (walls_snapshot[i].row > 0 && walls_snapshot[i].row < ROW - 1 &&
                actual_col > 0 && actual_col < COLUMN - 1)
            {
                map[walls_snapshot[i].row][actual_col] = WALL; // insert the '=' into the map
            }
        }
    }

    for (int i = 0; i < SHARD_COUNT; ++i)
    {
        if (!shards_snapshot[i].active) // check if the shards have been collected, if collected do not place the shard
        {
            continue;
        }
        int actual_col = 1 + ((shards_snapshot[i].offset % INTERIOR_WIDTH) + INTERIOR_WIDTH) % INTERIOR_WIDTH;
        if (shards_snapshot[i].row > 0 && shards_snapshot[i].row < ROW - 1 &&
            actual_col > 0 && actual_col < COLUMN - 1)
        {
            map[shards_snapshot[i].row][actual_col] = SHARD; // place the shards
        }
    }

    if (player_row >= 0 && player_row < ROW && player_col >= 0 && player_col < COLUMN)
    {
        map[player_row][player_col] = PLAYER; // Initialize the position of the player '0'
    }

    map_print();

    // Track # of shards
    int collected = SHARD_COUNT - shards_left;
    printf("Gold collected: %d/%d\n", collected, SHARD_COUNT);
    printf("Controls: W/A/S/D to move, Q to quit.\n");

    if (state_snapshot == GAME_WIN)
    {
        printf("You win the game! Congratulations!\n");
    }
    else if (state_snapshot == GAME_LOSS)
    {
        printf("You hit a wall. Game over.\n");
    }
    else if (state_snapshot == GAME_QUIT)
    {
        printf("You quit the game. Thanks for playing.\n");
    }

    fflush(stdout);
}

/* wall and shard threads */
static void *wall_thread(void *arg)
{
    int idx = *((int *)arg); // which wall does the thread controls
    while (true)
    {
        usleep(WALL_MOVE_INTERVAL_USEC); // control the speed of the walls moving 0.16s 
        pthread_mutex_lock(&state_mutex);
        if (game_state != GAME_PLAYING) // stop if the game is over
        {
            pthread_mutex_unlock(&state_mutex);
            break;
        }
        Wall *w = &walls[idx];
        w->offset = (w->offset + w->direction + INTERIOR_WIDTH) % INTERIOR_WIDTH;

        check_for_collisions_locked(); // check if its collide
        pthread_mutex_unlock(&state_mutex);
    }
    return NULL;
}

static void *shard_thread(void *arg)
{
    int idx = *((int *)arg);
    while (true)
    {
        usleep(SHARD_MOVE_INTERVAL_USEC);
        pthread_mutex_lock(&state_mutex);
        if (game_state != GAME_PLAYING)
        {
            pthread_mutex_unlock(&state_mutex);
            break;
        }
        Shard *s = &shards[idx];
        if (s->active)
        {
            s->offset = (s->offset + s->direction + INTERIOR_WIDTH) % INTERIOR_WIDTH;
        }
        check_for_collisions_locked();
        pthread_mutex_unlock(&state_mutex);
    }
    return NULL;
}

static void *input_thread(void *arg)
{
    (void)arg;
    while (true)
    {
        if (kbhit())
        {
            int raw = getchar();
            if (raw == EOF)
            {
                continue;
            }
            char ch = (char)toupper((unsigned char)raw);

            pthread_mutex_lock(&state_mutex);
            if (game_state != GAME_PLAYING)
            {
                pthread_mutex_unlock(&state_mutex);
                break;
            }

            if (ch == 'Q')
            {
                game_state = GAME_QUIT;
                pthread_mutex_unlock(&state_mutex);
                break;
            }

            int new_row = player_x;
            int new_col = player_y;
            if (ch == 'W' && player_x > 1) new_row -= 1;         // move up
            else if (ch == 'S' && player_x < ROW - 2) new_row += 1;  // move down
            else if (ch == 'A' && player_y > 1) new_col -= 1;    // move left
            else if (ch == 'D' && player_y < COLUMN - 2) new_col += 1; // move right

            // player's position update
            player_x = new_row;
            player_y = new_col;

            check_for_collisions_locked(); // check if its hit the wall
            pthread_mutex_unlock(&state_mutex);
        }

        usleep(5000);

        // check exit condition
        pthread_mutex_lock(&state_mutex);
        if (game_state != GAME_PLAYING)
        {
            pthread_mutex_unlock(&state_mutex);
            break;
        }
        pthread_mutex_unlock(&state_mutex);
    }
    return NULL;
}

/* main function */
int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    srand((unsigned int)time(NULL)); // random initialization fo the shards position
    initialise_state(); // initialize player's position
    clamp_offsets(); // ensure walls and shards are within the box

    pthread_t wall_threads[WALL_COUNT];
    pthread_t shard_threads[SHARD_COUNT];
    pthread_t input_tid;
    int wall_indices[WALL_COUNT];
    int shard_indices[SHARD_COUNT];

    // create input thread
    if (pthread_create(&input_tid, NULL, input_thread, NULL) != 0)
    {
        perror("Failed to create input thread"); 
        return EXIT_FAILURE;
    }

    // create wall thread
    for (int i = 0; i < WALL_COUNT; ++i)
    {
        wall_indices[i] = i;
        if (pthread_create(&wall_threads[i], NULL, wall_thread, &wall_indices[i]) != 0)
        {
            perror("Failed to create wall thread");
            return EXIT_FAILURE;
        }
    }
        
    // create shard thread
    for (int i = 0; i < SHARD_COUNT; ++i)
    {
        shard_indices[i] = i;
        if (pthread_create(&shard_threads[i], NULL, shard_thread, &shard_indices[i]) != 0)
        {
            perror("Failed to create shard thread");
            return EXIT_FAILURE;
        }
    }

    bool running = true;

    // Take the snapshot -> release state to move things -> render scene (draw the walls, player and shards)
    while (running)
    {
        pthread_mutex_lock(&state_mutex);
        GameState state_snapshot = game_state;
        int player_row = player_x;
        int player_col = player_y;
        Wall walls_snapshot[WALL_COUNT];
        Shard shards_snapshot[SHARD_COUNT];
        memcpy(walls_snapshot, walls, sizeof(walls_snapshot));
        memcpy(shards_snapshot, shards, sizeof(shards_snapshot));
        int shards_left = shards_remaining;
        pthread_mutex_unlock(&state_mutex);

        render_scene(state_snapshot, player_row, player_col, walls_snapshot, shards_snapshot, shards_left);

        if (state_snapshot != GAME_PLAYING) // if the game ended (win / lose)
        {
            running = false;
        }

        usleep(RENDER_INTERVAL_USEC);
    }

    pthread_join(input_tid, NULL);
    for (int i = 0; i < WALL_COUNT; ++i)
    {
        pthread_join(wall_threads[i], NULL);
    }
    for (int i = 0; i < SHARD_COUNT; ++i)
    {
        pthread_join(shard_threads[i], NULL);
    }

    return 0;
}
