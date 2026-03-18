#include <stm32f031x6.h>
#include "display.h"

/* ── forward declarations ── */
void initClock(void);
void initSysTick(void);
void SysTick_Handler(void);
void delay(volatile uint32_t dly);
void setupIO(void);
void enablePullUp(GPIO_TypeDef *Port, uint32_t BitNumber);
void pinMode(GPIO_TypeDef *Port, uint32_t BitNumber, uint32_t Mode);

/* ── timing ── */
volatile uint32_t milliseconds;

/* ────────────────────────────────────────────────────
   SNAKE GAME CONFIG
   Screen  : 128 × 160  (ST7735)
   Cell    : 8 × 8 px
   Grid    : 15 × 19 cells  (fits neatly inside the screen)
   ──────────────────────────────────────────────────── */
#define CELL        8
#define GRID_W      15
#define GRID_H      19
#define GRID_X0     4        /* left margin in pixels  */
#define GRID_Y0     4        /* top  margin in pixels  */

#define MAX_LEN     (GRID_W * GRID_H)   /* absolute maximum snake length */
#define INIT_LEN    4
#define STEP_MS     160      /* ms between moves (game speed) */

/* colours (RGB565 packed as used by this display driver) */
#define COL_BG      RGBToWord(0x00, 0x00, 0x00)   /* black        */
#define COL_BORDER  RGBToWord(0x40, 0x40, 0x40)   /* dark grey    */
#define COL_SNAKE   RGBToWord(0x00, 0xff, 0x00)   /* green        */
#define COL_HEAD    RGBToWord(0x00, 0xff, 0xaa)   /* bright cyan  */
#define COL_FOOD    RGBToWord(0xff, 0x20, 0x20)   /* red          */
#define COL_TEXT    RGBToWord(0xff, 0xff, 0x00)   /* yellow       */

/* directions */
#define DIR_UP    0
#define DIR_DOWN  1
#define DIR_LEFT  2
#define DIR_RIGHT 3

/* ── snake body ring-buffer ── */
typedef struct { int8_t x; int8_t y; } Point;

static Point body[MAX_LEN];
static uint16_t head_idx;   /* index into body[] of the current head */
static uint16_t length;     /* current number of occupied cells      */

/* food position */
static Point food;

/* direction & score */
static uint8_t  dir;
static uint8_t  next_dir;   /* buffered input                        */
static uint16_t score;
static uint8_t  alive;

/* ── tiny PRNG (LCG) for food placement ── */
static uint32_t rng_state = 12345;
static uint32_t rng_next(void)
{
    rng_state = rng_state * 1664525u + 1013904223u;
    return rng_state;
}

/* ── helper: draw one cell ── */
static void draw_cell(int8_t cx, int8_t cy, uint16_t colour)
{
    fillRectangle(
        (uint16_t)(GRID_X0 + cx * CELL),
        (uint16_t)(GRID_Y0 + cy * CELL),
        CELL, CELL, colour);
}

/* ── check whether grid position (cx,cy) is occupied by the snake ── */
static uint8_t cell_occupied(int8_t cx, int8_t cy)
{
    uint16_t i;
    for (i = 0; i < length; i++)
    {
        uint16_t idx = (head_idx + MAX_LEN - i) % MAX_LEN;
        if (body[idx].x == cx && body[idx].y == cy)
            return 1;
    }
    return 0;
}

/* ── place food on a random empty cell ── */
static void place_food(void)
{
    int8_t fx, fy;
    do {
        fx = (int8_t)((rng_next() >> 8) % GRID_W);
        fy = (int8_t)((rng_next() >> 8) % GRID_H);
    } while (cell_occupied(fx, fy));
    food.x = fx;
    food.y = fy;
    draw_cell(fx, fy, COL_FOOD);
}

/* ── draw the border around the play area ── */
static void draw_border(void)
{
    uint16_t x0 = GRID_X0 - 2;
    uint16_t y0 = GRID_Y0 - 2;
    uint16_t w  = GRID_W * CELL + 4;
    uint16_t h  = GRID_H * CELL + 4;
    drawRectangle(x0, y0, w, h, COL_BORDER);
    drawRectangle(x0+1, y0+1, w-2, h-2, COL_BORDER);
}

/* ── initialise / restart the game ── */
static void game_init(void)
{
    uint16_t i;

    /* clear play area */
    fillRectangle(GRID_X0, GRID_Y0,
                  GRID_W * CELL, GRID_H * CELL, COL_BG);
    draw_border();

    /* place snake horizontally in the middle */
    length   = INIT_LEN;
    head_idx = INIT_LEN - 1;
    dir      = DIR_RIGHT;
    next_dir = DIR_RIGHT;
    score    = 0;
    alive    = 1;

    for (i = 0; i < INIT_LEN; i++)
    {
        body[i].x = (int8_t)(2 + i);
        body[i].y = (int8_t)(GRID_H / 2);
        draw_cell(body[i].x, body[i].y,
                  (i == INIT_LEN - 1) ? COL_HEAD : COL_SNAKE);
    }

    place_food();

    /* score label */
    fillRectangle(0, GRID_Y0 + GRID_H * CELL + 6, 128, 14, COL_BG);
    printText("SCORE:", 4, GRID_Y0 + GRID_H * CELL + 6,
              COL_TEXT, COL_BG);
    printNumber(score, 46, GRID_Y0 + GRID_H * CELL + 6,
                COL_TEXT, COL_BG);
}

/* ── one game step ── */
static void game_step(void)
{
    /* apply buffered direction (ignore 180° reversal) */
    if (!((dir == DIR_UP    && next_dir == DIR_DOWN)  ||
          (dir == DIR_DOWN  && next_dir == DIR_UP)    ||
          (dir == DIR_LEFT  && next_dir == DIR_RIGHT) ||
          (dir == DIR_RIGHT && next_dir == DIR_LEFT)))
    {
        dir = next_dir;
    }

    /* compute new head position */
    Point new_head = body[head_idx];
    if      (dir == DIR_UP)    new_head.y--;
    else if (dir == DIR_DOWN)  new_head.y++;
    else if (dir == DIR_LEFT)  new_head.x--;
    else                       new_head.x++;

    /* wall collision */
    if (new_head.x < 0 || new_head.x >= GRID_W ||
        new_head.y < 0 || new_head.y >= GRID_H)
    {
        alive = 0;
        return;
    }

    /* self collision */
    if (cell_occupied(new_head.x, new_head.y))
    {
        alive = 0;
        return;
    }

    /* erase tail BEFORE advancing head (unless we just ate) */
    uint8_t ate = (new_head.x == food.x && new_head.y == food.y);

    if (!ate)
    {
        /* find tail index */
        uint16_t tail_idx = (head_idx + MAX_LEN - (length - 1)) % MAX_LEN;
        draw_cell(body[tail_idx].x, body[tail_idx].y, COL_BG);
    }

    /* re-colour old head as body */
    draw_cell(body[head_idx].x, body[head_idx].y, COL_SNAKE);

    /* advance head */
    head_idx = (head_idx + 1) % MAX_LEN;
    body[head_idx] = new_head;
    draw_cell(new_head.x, new_head.y, COL_HEAD);

    if (ate)
    {
        length++;
        score++;
        /* update score display */
        fillRectangle(46, GRID_Y0 + GRID_H * CELL + 6, 50, 8, COL_BG);
        printNumber(score, 46, GRID_Y0 + GRID_H * CELL + 6,
                    COL_TEXT, COL_BG);

        if (length < MAX_LEN)
            place_food();
        /* else: player wins – game will continue without food */
    }
}

/* ── game over screen ── */
static void game_over(void)
{
    fillRectangle(20, 60, 88, 40, RGBToWord(0x20,0x00,0x00));
    drawRectangle(20, 60, 88, 40, COL_FOOD);
    printTextX2("DEAD!", 28, 68, COL_FOOD, RGBToWord(0x20,0x00,0x00));
    printText("Press any key", 18, 90, COL_TEXT, RGBToWord(0x20,0x00,0x00));
}

/* ════════════════════════════════════════════════════
   MAIN
   ════════════════════════════════════════════════════ */
int main(void)
{
    initClock();
    initSysTick();
    setupIO();

    game_init();

    uint32_t last_step = milliseconds;

    while (1)
    {
        /* ── read buttons ── */
        /* PB5 = left, PB4 = right, PA8 = up, PA11 = down  (active LOW) */
        if ((GPIOB->IDR & (1 << 4)) == 0)  next_dir = DIR_RIGHT;
        if ((GPIOB->IDR & (1 << 5)) == 0)  next_dir = DIR_LEFT;
        if ((GPIOA->IDR & (1 << 8))  == 0) next_dir = DIR_UP;
        if ((GPIOA->IDR & (1 << 11)) == 0) next_dir = DIR_DOWN;

        if (!alive)
        {
            game_over();
            /* wait for any button press, then restart */
            while (
                (GPIOB->IDR & (1 << 4)) &&
                (GPIOB->IDR & (1 << 5)) &&
                (GPIOA->IDR & (1 << 8))  &&
                (GPIOA->IDR & (1 << 11)))
            {
                __asm(" wfi ");
            }
            delay(200);
            game_init();
            last_step = milliseconds;
            continue;
        }

        /* ── advance game at fixed rate ── */
        if ((milliseconds - last_step) >= STEP_MS)
        {
            last_step = milliseconds;
            game_step();
        }
        else
        {
            __asm(" wfi ");
        }
    }

    return 0;
}

/* ════════════════════════════════════════════════════
   SYSTEM / IO SETUP  (unchanged from original)
   ════════════════════════════════════════════════════ */
void initSysTick(void)
{
    SysTick->LOAD = 48000;   /* 1 ms at 48 MHz */
    SysTick->CTRL = 7;
    SysTick->VAL  = 10;
    __asm(" cpsie i ");
}
void SysTick_Handler(void)
{
    milliseconds++;
}
void initClock(void)
{
    RCC->CR &= ~(1u << 24);
    while (RCC->CR & (1 << 25));

    FLASH->ACR |=  (1 << 0);
    FLASH->ACR &= ~((1u << 2) | (1u << 1));
    FLASH->ACR |=  (1 << 4);

    RCC->CFGR &= ~((1u<<21)|(1u<<20)|(1u<<19)|(1u<<18));
    RCC->CFGR |=  ((1<<21)|(1<<19));   /* PLL ×12 → 48 MHz */
    RCC->CFGR |=  (1<<14);             /* ADC prescaler /4  */

    RCC->CR   |=  (1<<24);
    RCC->CFGR |=  (1<<1);              /* PLL as system clock */
}
void delay(volatile uint32_t dly)
{
    uint32_t end = dly + milliseconds;
    while (milliseconds != end)
        __asm(" wfi ");
}
void enablePullUp(GPIO_TypeDef *Port, uint32_t BitNumber)
{
    Port->PUPDR &= ~(3u << BitNumber * 2);
    Port->PUPDR |=  (1u << BitNumber * 2);
}
void pinMode(GPIO_TypeDef *Port, uint32_t BitNumber, uint32_t Mode)
{
    uint32_t v = Port->MODER;
    v &= ~(3u  << (BitNumber * 2));
    v |=  (Mode << (BitNumber * 2));
    Port->MODER = v;
}
void setupIO(void)
{
    RCC->AHBENR |= (1 << 18) | (1 << 17);  /* enable GPIOA + GPIOB */
    display_begin();

    /* four directional buttons – inputs with pull-up */
    pinMode(GPIOB, 4, 0);   /* right */
    pinMode(GPIOB, 5, 0);   /* left  */
    pinMode(GPIOA, 8, 0);   /* up    */
    pinMode(GPIOA,11, 0);   /* down  */

    enablePullUp(GPIOB, 4);
    enablePullUp(GPIOB, 5);
    enablePullUp(GPIOA, 8);
    enablePullUp(GPIOA,11);
}
