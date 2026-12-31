#include "stm32f4xx_hal.h"
#include "matrix.h"
#include "effects.h"
#include <stdlib.h>
#include <math.h>
#include <stdbool.h>
#include <string.h>
#include "mic.h"

// Затухание снега за кадр (из 256): чем ближе к 256, тем дольше шлейф.
// При 180/185 снежинка гасла к 8-10 строке и нижние 4 ряда оставались тёмными;
// 215/240 доживает до нижней строки, оставаясь заметной.
#define SNOW_FADE_RG  185
#define SNOW_FADE_B   205

// --- Эффект: Новогодний снегопад ---
void Effect_Snowfall(void) {
    // 1. Плавное затухание всех пикселей (создает красивый шлейф)
    for (uint16_t i = 0; i < NUM_LEDS; i++) {
        led_rgb[i][0] = (led_rgb[i][0] * SNOW_FADE_RG) >> 8; // ~84% от предыдущей яркости
        led_rgb[i][1] = (led_rgb[i][1] * SNOW_FADE_RG) >> 8;
        led_rgb[i][2] = (led_rgb[i][2] * SNOW_FADE_B) >> 8;  // синий гаснет медленнее
    }

    // 2. Сдвигаем матрицу вниз на 1 пиксель (идем снизу вверх)
    for (int8_t y = MATRIX_HEIGHT - 1; y > 0; y--) {
        for (uint8_t x = 0; x < MATRIX_WIDTH; x++) {
            uint16_t dst = (y % 2 == 0) ? (y * 16 + x) : (y * 16 + (15 - x));
            uint8_t prev_y = y - 1;
            uint16_t src = (prev_y % 2 == 0) ? (prev_y * 16 + x) : (prev_y * 16 + (15 - x));

            led_rgb[dst][0] = led_rgb[src][0];
            led_rgb[dst][1] = led_rgb[src][1];
            led_rgb[dst][2] = led_rgb[src][2];
        }
    }

    // 3. Очищаем верхнюю строку и генерируем новые снежинки
    for (uint8_t x = 0; x < MATRIX_WIDTH; x++) {
        WS2812_SetPixel(x, 0, 0, 0, 0);
        // С вероятностью ~12% появляется новая снежинка
        if ((rand() % 100) < 12) {
            // Безопасная яркость (~35% от максимума), холодный бело-голубой оттенок
            uint8_t brightness = 50 + (rand() % 40);
            WS2812_SetPixel(x, 0, brightness - 15, brightness - 5, brightness + 15);
        }
    }
}


#define MAX_RIPPLES 5       // Максимум одновременных волн на экране
#define MAX_RADIUS  23.0f   // Максимальный радиус (диагональ матрицы 16x16 ~ 22.6)

typedef struct {
    float x;
    float y;
    float radius;
    uint8_t start_hue;      // Начальный оттенок (холодный спектр: 100..175)
    uint8_t active;
} Ripple_t;

// Состояние анимации вынесено на уровень файла, чтобы его можно было сбросить при смене эффекта
static Ripple_t ripples[MAX_RIPPLES];
static uint8_t spawn_cooldown = 0;

// Простой конвертер HSV -> RGB (безопасная яркость: v <= 95 для LRS-35-5)
static void HSV_to_RGB_Safe(uint8_t h, uint8_t s, uint8_t v, uint8_t *r, uint8_t *g, uint8_t *b) {
    if (s == 0) {
        *r = *g = *b = v;
        return;
    }
    uint8_t region = h / 43;
    uint8_t remainder = (h - (region * 43)) * 6;

    uint8_t p = (v * (255 - s)) >> 8;
    uint8_t q = (v * (255 - ((s * remainder) >> 8))) >> 8;
    uint8_t t = (v * (255 - ((s * (255 - remainder)) >> 8))) >> 8;

    switch (region) {
        case 0:  *r = v; *g = t; *b = p; break;
        case 1:  *r = q; *g = v; *b = p; break;
        case 2:  *r = p; *g = v; *b = t; break;
        case 3:  *r = p; *g = q; *b = v; break;
        case 4:  *r = t; *g = p; *b = v; break;
        default: *r = v; *g = p; *b = q; break;
    }
}

// --- Эффект: Круги на воде от падающих камней ---
void Effect_WaterRipples(void) {
    // 1. Плавное затухание кадра для мягкого шлейфа волн
    for (uint16_t i = 0; i < NUM_LEDS; i++) {
        led_rgb[i][0] = (led_rgb[i][0] * 170) >> 8;
        led_rgb[i][1] = (led_rgb[i][1] * 170) >> 8;
        led_rgb[i][2] = (led_rgb[i][2] * 170) >> 8;
    }

    // 2. Проверяем условие спавна нового "камня"
    // Ищем самый свежий (наименьший) активный радиус
    float min_active_radius = 999.0f;
    for (uint8_t i = 0; i < MAX_RIPPLES; i++) {
        if (ripples[i].active && ripples[i].radius < min_active_radius) {
            min_active_radius = ripples[i].radius;
        }
    }

    if (spawn_cooldown > 0) {
        spawn_cooldown--;
    }

    // Новый камень падает, только если предыдущий круг отошел минимум на 2 шага
    if (spawn_cooldown == 0 && min_active_radius >= 2.0f) {
        // С вероятностью 25% на каждом кадре (создает рандомный интервал)
        if ((rand() % 100) < 25) {
            for (uint8_t i = 0; i < MAX_RIPPLES; i++) {
                if (!ripples[i].active) {
                    ripples[i].x = (float)(rand() % MATRIX_WIDTH);
                    ripples[i].y = (float)(rand() % MATRIX_HEIGHT);
                    ripples[i].radius = 0.0f;
                    // Рандомный стартовый цвет из холодной гаммы (зеленовато-голубой -> синий -> фиолетовый)
                    ripples[i].start_hue = 100 + (rand() % 75);
                    ripples[i].active = 1;
                    // Минимальная пауза перед следующей проверкой
                    spawn_cooldown = 3 + (rand() % 8);
                    break;
                }
            }
        }
    }

    // 3. Отрисовка и расширение всех активных кругов
    for (uint8_t i = 0; i < MAX_RIPPLES; i++) {
        if (!ripples[i].active) continue;

        // Вычисляем затухание яркости с расстоянием от центра (от 90 до 0)
        float progress = ripples[i].radius / MAX_RADIUS;
        if (progress >= 1.0f) {
            ripples[i].active = 0;
            continue;
        }
        uint8_t brightness = (uint8_t)(90.0f * (1.0f - progress));

        // Градиент цвета от холодного (start_hue: ~100..175) к теплому (0..45 — красный/оранжевый/желтый)
        // Идем по цветовому кругу через фиолетовый/пурпурный к красному и желтому
        uint8_t hue = (uint8_t)(ripples[i].start_hue + (uint8_t)(progress * 115.0f));

        uint8_t r, g, b;
        HSV_to_RGB_Safe(hue, 245, brightness, &r, &g, &b);

        // Проходим по пикселям матрицы и рисуем кольцо толщиной ~1.2 пикселя
        for (uint8_t y = 0; y < MATRIX_HEIGHT; y++) {
            for (uint8_t x = 0; x < MATRIX_WIDTH; x++) {
                float dx = (float)x - ripples[i].x;
                float dy = (float)y - ripples[i].y;
                float dist = sqrtf(dx * dx + dy * dy);

                // Если пиксель попадает на фронт волны
                float diff = fabsf(dist - ripples[i].radius);
                if (diff < 0.85f) {
                    // Сглаживание краев кольца (антиалиасинг)
                    float edge_factor = 1.0f - (diff / 0.85f);
                    uint8_t px_r = (uint8_t)(r * edge_factor);
                    uint8_t px_g = (uint8_t)(g * edge_factor);
                    uint8_t px_b = (uint8_t)(b * edge_factor);

                    // Аддитивное смешивание (если два круга пересекаются, цвета красиво складываются)
                    uint16_t idx = (y % 2 == 0) ? (y * 16 + x) : (y * 16 + (15 - x));
                    uint16_t sum_r = led_rgb[idx][0] + px_r;
                    uint16_t sum_g = led_rgb[idx][1] + px_g;
                    uint16_t sum_b = led_rgb[idx][2] + px_b;

                    // Ограничиваем максимум на уровне 100 для защиты БП LRS-35-5
                    led_rgb[idx][0] = (sum_r > 100) ? 100 : (uint8_t)sum_r;
                    led_rgb[idx][1] = (sum_g > 100) ? 100 : (uint8_t)sum_g;
                    led_rgb[idx][2] = (sum_b > 100) ? 100 : (uint8_t)sum_b;
                }
            }
        }

        // Расширяем круг на следующий шаг (скорость волны)
        ripples[i].radius += 0.45f;
    }
}

void Effect_WaterRipples_Reset(void) {
    for (uint8_t i = 0; i < MAX_RIPPLES; i++) {
        ripples[i].active = 0;
    }
    spawn_cooldown = 0;
}

// --- Эффект: Бегущий огонь (три червяка по 8 пикселей идут по строкам снизу вверх) ---
#define WORM_LEN        8
#define WORM_COUNT      3
#define WORM_SPEED      1   // шагов пути за кадр (2 -> вдвое быстрее)
#define WORM_PATH_LEN   (MATRIX_WIDTH * MATRIX_HEIGHT)   // длина пути по змейке (256 шагов)

typedef struct {
    uint16_t pos;       // шаг головы вдоль пути
    uint8_t r, g, b;    // чистый цвет червяка
} Worm_t;

// Начальные позиции разнесены по пути, чтобы червяки не шли друг за другом
static const uint16_t worm_start_pos[WORM_COUNT] = {
    0,
    WORM_PATH_LEN / 3,
    2 * WORM_PATH_LEN / 3
};

static Worm_t worms[WORM_COUNT] = {
    { 0,                     255, 0,   0   },  // красный
    { WORM_PATH_LEN / 3,     0,   255, 0   },  // зелёный
    { 2 * WORM_PATH_LEN / 3, 0,   0,   255 }   // синий
};

// Шаг пути -> координаты: строка слева направо / справа налево (змейка), снизу вверх
static void Worm_StepToXY(uint16_t step, uint8_t *x, uint8_t *y) {
    uint8_t row = (uint8_t)(step / MATRIX_WIDTH);   // 0 = нижняя строка матрицы
    uint8_t col = (uint8_t)(step % MATRIX_WIDTH);

    *y = (uint8_t)(MATRIX_HEIGHT - 1 - row);
    *x = (row % 2 == 0) ? col : (uint8_t)(MATRIX_WIDTH - 1 - col);
}

void Effect_FireWorms(void) {
    // Рисуем кадр с нуля: цвет червяков чистый, без шлейфа
    memset(led_rgb, 0, sizeof(led_rgb));

    for (uint8_t i = 0; i < WORM_COUNT; i++) {
        // Тело червяка — WORM_LEN пикселей пути от головы назад
        for (uint8_t k = 0; k < WORM_LEN; k++) {
            if (k > worms[i].pos) break;            // хвост ещё не въехал на матрицу
            uint16_t step = worms[i].pos - k;
            if (step >= WORM_PATH_LEN) continue;    // голова уже выше верхней строки

            uint8_t x, y;
            Worm_StepToXY(step, &x, &y);
            WS2812_SetPixel(x, y, worms[i].r, worms[i].g, worms[i].b);
        }

        // Сдвиг на шаг вверх; вышел за верх — заходит заново с нижней строки
        worms[i].pos += WORM_SPEED;
        if (worms[i].pos >= WORM_PATH_LEN + WORM_LEN) {
            worms[i].pos = 0;
        }
    }
}

void Effect_FireWorms_Reset(void) {
    for (uint8_t i = 0; i < WORM_COUNT; i++) {
        worms[i].pos = worm_start_pos[i];
    }
}

// --- ДИАГНОСТИКА (временный эффект): статичная заливка + метки концов цепочки ---
void Effect_TestFill(void) {
    static uint8_t tick = 0;
    static uint8_t on = 1;

    // Меняем фазу примерно раз в полсекунды (8 кадров по 65 мс)
    if (++tick >= 8) {
        tick = 0;
        on ^= 1;
    }

    // Поле мигает целиком: диод, который не обновляется, сразу видно
    uint8_t level = on ? 60 : 0;
    for (uint16_t i = 0; i < NUM_LEDS; i++) {
        led_rgb[i][0] = level;
        led_rgb[i][1] = level;
        led_rgb[i][2] = level;
    }

    if (on) {
        // Метки концов цепочки: индекс 0 — красный, индекс 255 — синий
        led_rgb[0][0] = 255; led_rgb[0][1] = 0; led_rgb[0][2] = 0;
        led_rgb[NUM_LEDS - 1][0] = 0; led_rgb[NUM_LEDS - 1][1] = 0; led_rgb[NUM_LEDS - 1][2] = 255;
    }
}

// --- Эффект: надпись «УРРРА!» — буквы вырастают из точки и краснеют ---
#define GLYPH_W        10
#define GLYPH_H        14
#define GLYPH_OFF_X    ((MATRIX_WIDTH  - GLYPH_W) / 2)   // 3 — центрирование по X
#define GLYPH_OFF_Y    ((MATRIX_HEIGHT - GLYPH_H) / 2)   // 1 — центрирование по Y

#define TEXT_SEQ_LEN      6   // У Р Р Р А !
#define TEXT_GROW_STEPS  12   // шагов роста буквы (шаг = один период кадра)
#define TEXT_HOLD_STEPS   6   // сколько шагов держим готовую красную букву
#define TEXT_BLANK_MS   500   // чёрная пауза после «!» перед новой серией, мс

// Фон: тёмно-фиолетовый (левый верх) -> тёмно-зелёный (правый низ).
// Значения подобраны так, чтобы фон был заметен, но сильно уступал
// по яркости красной букве.
#define TEXT_BG_R0  10
#define TEXT_BG_G0   0
#define TEXT_BG_B0  18
#define TEXT_BG_R1   0
#define TEXT_BG_G1  15
#define TEXT_BG_B1   6

// Глифы 10x14: старший бит строки — левая колонка (x = 0)
static const uint16_t glyph_U[GLYPH_H] = {
    0b1100000011, // ##......##
    0b1100000011, // ##......##
    0b1100000011, // ##......##
    0b0110000110, // .##....##.
    0b0110000110, // .##....##.
    0b0011001100, // ..##..##..
    0b0011001100, // ..##..##..
    0b0001111000, // ...####...
    0b0000110000, // ....##....
    0b0000110000, // ....##....
    0b0000110000, // ....##....
    0b0000110000, // ....##....
    0b0001100000, // ...##.....
    0b0111000000  // .###......
};

static const uint16_t glyph_R[GLYPH_H] = {
    0b0111111110, // .#########.
    0b1111111111, // ##########
    0b1100000011, // ##......##
    0b1100000011, // ##......##
    0b1100000011, // ##......##
    0b1111111111, // ##########
    0b0111111110, // .#########.
    0b1100000000, // ##........
    0b1100000000, // ##........
    0b1100000000, // ##........
    0b1100000000, // ##........
    0b1100000000, // ##........
    0b1100000000, // ##........
    0b1100000000  // ##........
};

static const uint16_t glyph_A[GLYPH_H] = {
    0b0001111000, // ...####...
    0b0001111000, // ...####...
    0b0011001100, // ..##..##..
    0b0011001100, // ..##..##..
    0b0110000110, // .##....##.
    0b0110000110, // .##....##.
    0b1100000011, // ##......##
    0b1111111111, // ##########
    0b1111111111, // ##########
    0b1100000011, // ##......##
    0b1100000011, // ##......##
    0b1100000011, // ##......##
    0b1100000011, // ##......##
    0b1100000011  // ##......##
};

static const uint16_t glyph_BANG[GLYPH_H] = {
    0b0000110000, // ....##....
    0b0000110000, // ....##....
    0b0000110000, // ....##....
    0b0000110000, // ....##....
    0b0000110000, // ....##....
    0b0000110000, // ....##....
    0b0000110000, // ....##....
    0b0000110000, // ....##....
    0b0000110000, // ....##....
    0b0000110000, // ....##....
    0b0000000000, // ..........
    0b0000000000, // ..........
    0b0000110000, // ....##....
    0b0000110000  // ....##....
};

static const uint16_t *const text_seq[TEXT_SEQ_LEN] = {
    glyph_U, glyph_R, glyph_R, glyph_R, glyph_A, glyph_BANG
};

static uint8_t  text_seq_idx = 0;      // текущий символ последовательности
static uint8_t  text_step = 0;         // шаг внутри жизни буквы
static uint32_t text_next_ms = 0;      // время следующего шага
static uint8_t  text_spawn_x = 0;      // точка появления буквы
static uint8_t  text_spawn_y = 0;
static uint8_t  text_r0 = 0, text_g0 = 0, text_b0 = 0;   // стартовый цвет буквы
static uint8_t  text_inited = 0;
static uint8_t  text_blank = 0;        // 1 — чёрная пауза между сериями
static uint32_t text_blank_until = 0;  // когда пауза закончится

// Экранные координаты (x = 0 слева): панель уложена зеркально по X, поэтому
// перед записью в матрицу координата X отражается.
static void Text_SetPixel(uint8_t x, uint8_t y, uint8_t r, uint8_t g, uint8_t b) {
    if (x >= MATRIX_WIDTH || y >= MATRIX_HEIGHT) return;
    WS2812_SetPixel((uint8_t)(MATRIX_WIDTH - 1 - x), y, r, g, b);
}

// Новая точка появления и новый яркий оттенок (заведомо не красный)
static void Text_RandomStart(void) {
    text_spawn_x = (uint8_t)(rand() % MATRIX_WIDTH);
    text_spawn_y = (uint8_t)(rand() % MATRIX_HEIGHT);

    uint8_t hue = (uint8_t)(30 + (rand() % 190));   // 30..219: от жёлто-зелёного до пурпурного
    HSV_to_RGB_Safe(hue, 255, 255, &text_r0, &text_g0, &text_b0);
}

// Погасить весь экран
static void Text_Clear(void) {
    for (uint8_t y = 0; y < MATRIX_HEIGHT; y++) {
        for (uint8_t x = 0; x < MATRIX_WIDTH; x++) {
            Text_SetPixel(x, y, 0, 0, 0);
        }
    }
}

void Effect_TextUrra(void) {
    uint32_t now = HAL_GetTick();
    uint16_t step_ms = (effect_speed_ms != 0) ? effect_speed_ms : 65;

    if (!text_inited) {
        text_inited = 1;
        text_seq_idx = 0;
        text_step = 0;
        Text_RandomStart();
        text_next_ms = now + step_ms;
    }

    // Чёрная пауза после «!» — экран погашен TEXT_BLANK_MS
    if (text_blank) {
        if ((int32_t)(now - text_blank_until) < 0) {
            Text_Clear();
            return;
        }
        // Пауза вышла — запускаем серию заново с «У»
        text_blank = 0;
        text_seq_idx = 0;
        text_step = 0;
        Text_RandomStart();
        text_next_ms = now + step_ms;
    }

    // Неблокирующее продвижение по шагам по HAL_GetTick()
    while ((int32_t)(now - text_next_ms) >= 0) {
        text_next_ms += step_ms;

        if (text_step >= TEXT_GROW_STEPS + TEXT_HOLD_STEPS) {
            text_step = 0;
            if (text_seq_idx >= (uint8_t)(TEXT_SEQ_LEN - 1)) {
                // «!» отстоялся — гасим экран на паузу
                text_blank = 1;
                text_blank_until = now + TEXT_BLANK_MS;
                Text_Clear();
                return;
            }
            text_seq_idx++;
            Text_RandomStart();
        } else {
            text_step++;
        }
    }

    uint8_t progress = (uint8_t)((text_step * 100) / TEXT_GROW_STEPS);
    if (progress > 100) progress = 100;

    // Цвет: от стартового оттенка к чистому красному
    uint8_t r = (uint8_t)((int16_t)text_r0 + ((int16_t)(255 - text_r0) * progress) / 100);
    uint8_t g = (uint8_t)((int16_t)text_g0 - ((int16_t)text_g0 * progress) / 100);
    uint8_t b = (uint8_t)((int16_t)text_b0 - ((int16_t)text_b0 * progress) / 100);

    // Фон: диагональный градиент от тёмно-фиолетового к тёмно-зелёному
    for (uint8_t y = 0; y < MATRIX_HEIGHT; y++) {
        for (uint8_t x = 0; x < MATRIX_WIDTH; x++) {
            int16_t k = (int16_t)x + (int16_t)y;   // 0..30
            uint8_t br = (uint8_t)(TEXT_BG_R0 + ((TEXT_BG_R1 - TEXT_BG_R0) * k) / 30);
            uint8_t bg = (uint8_t)(TEXT_BG_G0 + ((TEXT_BG_G1 - TEXT_BG_G0) * k) / 30);
            uint8_t bb = (uint8_t)(TEXT_BG_B0 + ((TEXT_BG_B1 - TEXT_BG_B0) * k) / 30);
            Text_SetPixel(x, y, br, bg, bb);
        }
    }

    // Буква: каждый пиксель глифа летит от точки появления к своему месту
    const uint16_t *glyph = text_seq[text_seq_idx];

    for (uint8_t gy = 0; gy < GLYPH_H; gy++) {
        uint16_t row = glyph[gy];
        if (row == 0) continue;

        for (uint8_t gx = 0; gx < GLYPH_W; gx++) {
            if ((row & (uint16_t)(1U << (GLYPH_W - 1 - gx))) == 0) continue;

            int16_t tx = (int16_t)GLYPH_OFF_X + (int16_t)gx;
            int16_t ty = (int16_t)GLYPH_OFF_Y + (int16_t)gy;

            int16_t cx = (int16_t)text_spawn_x + ((tx - (int16_t)text_spawn_x) * (int16_t)progress) / 100;
            int16_t cy = (int16_t)text_spawn_y + ((ty - (int16_t)text_spawn_y) * (int16_t)progress) / 100;

            if (cx < 0) cx = 0; else if (cx > MATRIX_WIDTH - 1) cx = MATRIX_WIDTH - 1;
            if (cy < 0) cy = 0; else if (cy > MATRIX_HEIGHT - 1) cy = MATRIX_HEIGHT - 1;

            Text_SetPixel((uint8_t)cx, (uint8_t)cy, r, g, b);
        }
    }
}

void Effect_TextUrra_Reset(void) {
    text_inited = 0;
    text_step = 0;
    text_seq_idx = 0;
    text_next_ms = 0;
    text_blank = 0;
    text_blank_until = 0;
}

// ============================================================================
// Салют, эквалайзер, камин, «Матрица», плазма
// ============================================================================

// Экранные координаты: x = 0 слева, y = 0 СВЕРХУ — так же, как в матрице
// проекта (в Worm_StepToXY row 0 соответствует y = MATRIX_HEIGHT - 1).
// Поэтому разворот по Y, который предполагал исходный код, не нужен.
static inline void SetXY(uint8_t x, uint8_t y, uint8_t r, uint8_t g, uint8_t b) {
    WS2812_SetPixel(x, y, r, g, b);
}

// Синус на 64 шага (значения 0..255) — быстрые вычисления без math.h
static const uint8_t SIN64[64] = {
    128,140,152,165,176,188,198,208,218,226,234,240,245,250,253,254,
    255,254,253,250,245,240,234,226,218,208,198,188,176,165,152,140,
    128,115,103, 90, 79, 67, 57, 47, 37, 29, 21, 15, 10,  5,  2,  1,
      0,  1,  2,  5, 10, 15, 21, 29, 37, 47, 57, 67, 79, 90,103,115
};

// --- Эффект: новогодний салют (залпы по таймеру) ---
#define FW_SPARKS 20

typedef struct {
    int16_t x, y;     // координаты в формате 8.8 (умножены на 256)
    int16_t vx, vy;   // скорость
} Spark_t;

static uint8_t  fw_state = 0;      // 0 — пауза, 1 — взлёт ракеты, 2 — взрыв искр
static uint16_t fw_timer = 0;
static int16_t  fw_rx, fw_ry, fw_rvy, fw_target_y;
static uint8_t  fw_hue = 0;
static uint8_t  fw_life = 0;
static Spark_t  fw_sparks[FW_SPARKS];

void Effect_Fireworks_Reset(void) {
    fw_state = 0;
    fw_timer = 0;
    fw_life = 0;
}

void Effect_Fireworks(void) {
    // Плавное затухание хвостов вместо резкой очистки
    for (uint16_t i = 0; i < NUM_LEDS; i++) {
        led_rgb[i][0] = (led_rgb[i][0] * 180) >> 8;
        led_rgb[i][1] = (led_rgb[i][1] * 180) >> 8;
        led_rgb[i][2] = (led_rgb[i][2] * 180) >> 8;
    }

    if (fw_state == 0) {
        if (++fw_timer >= 18) {          // пауза между залпами (~1.2 с при кадре 65 мс)
            fw_timer = 0;
            fw_state = 1;
            fw_rx = (int16_t)((3 + (rand() % 10)) << 8);
            fw_ry = 15 << 8;             // старт с нижней строки (y = 15 — низ экрана)
            fw_target_y = (int16_t)((2 + (rand() % 6)) << 8);
            fw_rvy = -190;
            fw_hue = (uint8_t)(rand() & 0xFF);
        }
    } else if (fw_state == 1) {
        fw_ry += fw_rvy;
        fw_rvy += 4;                     // лёгкое торможение при взлёте
        uint8_t r, g, b;
        HSV_to_RGB_Safe(fw_hue, 120, 255, &r, &g, &b);
        SetXY((uint8_t)(fw_rx >> 8), (uint8_t)(fw_ry >> 8), r, g, b);

        if (fw_ry <= fw_target_y || fw_rvy >= -30) {
            fw_state = 2;
            fw_life = 255;
            for (uint8_t i = 0; i < FW_SPARKS; i++) {
                fw_sparks[i].x = fw_rx;
                fw_sparks[i].y = fw_ry;
                uint8_t ang = (uint8_t)((i * 64) / FW_SPARKS);
                int16_t spd = (int16_t)(70 + (rand() % 90));
                int16_t cos_v = (int16_t)SIN64[(ang + 16) & 63] - 128;
                int16_t sin_v = (int16_t)SIN64[ang & 63] - 128;
                fw_sparks[i].vx = (int16_t)((cos_v * spd) >> 7);
                fw_sparks[i].vy = (int16_t)((sin_v * spd) >> 7);
            }
        }
    } else {
        uint8_t active = 0;
        for (uint8_t i = 0; i < FW_SPARKS; i++) {
            fw_sparks[i].x += fw_sparks[i].vx;
            fw_sparks[i].y += fw_sparks[i].vy;
            fw_sparks[i].vy += 6;                        // гравитация тянет искры вниз
            fw_sparks[i].vx = (int16_t)((fw_sparks[i].vx * 240) >> 8);

            int16_t px = fw_sparks[i].x >> 8;
            int16_t py = fw_sparks[i].y >> 8;
            if (px >= 0 && px < MATRIX_WIDTH && py >= 0 && py < MATRIX_HEIGHT) {
                uint8_t r, g, b;
                // в конце жизни искры слегка мерцают золотым
                uint8_t sat = (fw_life < 90 && (rand() & 1)) ? 60 : 255;
                HSV_to_RGB_Safe((uint8_t)(fw_hue + (i * 4)), sat, fw_life, &r, &g, &b);
                SetXY((uint8_t)px, (uint8_t)py, r, g, b);
                active = 1;
            }
        }
        if (fw_life > 11) fw_life -= 11; else fw_life = 0;
        if (fw_life == 0 || !active) fw_state = 0;
    }
}

// --- Эффект: эквалайзер по уровню с микрофона (масштаб MIC_LEVEL_DIV из mic.h) ---

static uint8_t audio_bars[MATRIX_WIDTH];
static uint8_t audio_peaks[MATRIX_WIDTH];
static uint8_t audio_peak_hold[MATRIX_WIDTH];

void Effect_AudioBars_Reset(void) {
    for (uint8_t x = 0; x < MATRIX_WIDTH; x++) {
        audio_bars[x] = 0;
        audio_peaks[x] = 0;
        audio_peak_hold[x] = 0;
    }
}

void Effect_AudioBars(void) {
    // Громкость -> уровень в столбиках 0..16 (с учётом MIC_EQ_SENSITIVITY)
    uint8_t level = Mic_VolumeToBars(Mic_GetVolume());

    memset(led_rgb, 0, sizeof(led_rgb));

    for (uint8_t x = 0; x < MATRIX_WIDTH; x++) {
        uint8_t dist = (x < 8) ? (uint8_t)(7 - x) : (uint8_t)(x - 8);
        int16_t target = (int16_t)level - (int16_t)(dist / 2) + ((rand() % 3) - 1);
        if (target < 0) target = 0;
        if (target > MATRIX_HEIGHT) target = MATRIX_HEIGHT;

        if ((uint8_t)target > audio_bars[x]) audio_bars[x] = (uint8_t)target;
        else if (audio_bars[x] > 0) audio_bars[x]--;

        if (audio_bars[x] >= audio_peaks[x]) {
            audio_peaks[x] = audio_bars[x];
            audio_peak_hold[x] = 8;
        } else if (audio_peak_hold[x] > 0) {
            audio_peak_hold[x]--;
        } else if (audio_peaks[x] > 0) {
            audio_peaks[x]--;
        }

        // Столбец растёт снизу вверх
        for (uint8_t h = 0; h < audio_bars[x]; h++) {
            uint8_t y = (uint8_t)(MATRIX_HEIGHT - 1 - h);
            if (h < 6)       SetXY(x, y, 0, 220, 40);      // зелёный низ
            else if (h < 12) SetXY(x, y, 255, 180, 0);     // жёлтая середина
            else             SetXY(x, y, 255, 20, 0);      // красный верх
        }
        // Белая точка-пик над столбцом
        if (audio_peaks[x] > 0 && audio_peaks[x] <= MATRIX_HEIGHT) {
            SetXY(x, (uint8_t)(MATRIX_HEIGHT - audio_peaks[x]), 180, 220, 255);
        }
    }
}

// --- Эффект: уютный камин с искрами ---
static uint8_t fireplace_heat[MATRIX_HEIGHT][MATRIX_WIDTH];

void Effect_Fireplace_Reset(void) {
    memset(fireplace_heat, 0, sizeof(fireplace_heat));
}

void Effect_Fireplace(void) {
    // 1. Остывание клеток
    for (uint8_t y = 0; y < MATRIX_HEIGHT; y++) {
        for (uint8_t x = 0; x < MATRIX_WIDTH; x++) {
            uint8_t cool = (uint8_t)(rand() % 18);
            fireplace_heat[y][x] = (fireplace_heat[y][x] > cool)
                                 ? (uint8_t)(fireplace_heat[y][x] - cool) : 0;
        }
    }

    // 2. Подъём тепла от нижней строки вверх
    for (uint8_t y = 0; y < MATRIX_HEIGHT - 1; y++) {
        for (uint8_t x = 0; x < MATRIX_WIDTH; x++) {
            uint8_t xl = (x == 0) ? 0 : (uint8_t)(x - 1);
            uint8_t xr = (x == MATRIX_WIDTH - 1) ? (uint8_t)(MATRIX_WIDTH - 1) : (uint8_t)(x + 1);
            fireplace_heat[y][x] = (uint8_t)(((uint16_t)fireplace_heat[y + 1][xl]
                                            + fireplace_heat[y + 1][x] * 2
                                            + fireplace_heat[y + 1][xr]) >> 2);
        }
    }

    // 3. Подброс новых углей внизу и редких искр
    for (uint8_t x = 0; x < MATRIX_WIDTH; x++) {
        if ((rand() & 3) != 0) {
            fireplace_heat[MATRIX_HEIGHT - 1][x] = (uint8_t)(170 + (rand() % 86));
        }
    }
    if ((rand() % 6) == 0) {
        fireplace_heat[MATRIX_HEIGHT - 5][2 + (rand() % 12)] = 255;   // вылетающая искра
    }

    // 4. Температура -> палитра огня
    for (uint8_t y = 0; y < MATRIX_HEIGHT; y++) {
        for (uint8_t x = 0; x < MATRIX_WIDTH; x++) {
            uint8_t t = fireplace_heat[y][x];
            uint8_t r, g, b;
            if (t < 85) {
                r = (uint8_t)(t * 3); g = 0; b = 0;
            } else if (t < 170) {
                r = 255; g = (uint8_t)((t - 85) * 3); b = 0;
            } else {
                r = 255; g = 255; b = (uint8_t)((t - 170) * 2);
            }
            SetXY(x, y, r, g, b);
        }
    }
}

// --- Эффект: цифровой дождь «Матрица» ---
static int8_t  rain_drop_y[MATRIX_WIDTH]  = { -2, -8, -4, -12, -1, -6, -10, -3, -9, -5, -14, -7, -2, -11, -4, -8 };
static uint8_t rain_speed_div[MATRIX_WIDTH] = { 1, 2, 1, 3, 1, 2, 2, 1, 3, 1, 2, 1, 2, 3, 1, 2 };
static uint8_t rain_tick = 0;

void Effect_MatrixRain_Reset(void) {
    static const int8_t start_y[MATRIX_WIDTH] = { -2, -8, -4, -12, -1, -6, -10, -3, -9, -5, -14, -7, -2, -11, -4, -8 };
    for (uint8_t x = 0; x < MATRIX_WIDTH; x++) {
        rain_drop_y[x] = start_y[x];
        rain_speed_div[x] = 1;
    }
    rain_tick = 0;
}

void Effect_MatrixRain(void) {
    rain_tick++;

    // Плавное затухание зелёного шлейфа
    for (uint16_t i = 0; i < NUM_LEDS; i++) {
        led_rgb[i][0] = (led_rgb[i][0] * 140) >> 8;
        led_rgb[i][1] = (led_rgb[i][1] * 195) >> 8;
        led_rgb[i][2] = (led_rgb[i][2] * 140) >> 8;
    }

    for (uint8_t x = 0; x < MATRIX_WIDTH; x++) {
        if ((rain_tick % rain_speed_div[x]) == 0) {
            if (rain_drop_y[x] >= 0 && rain_drop_y[x] < MATRIX_HEIGHT) {
                SetXY(x, (uint8_t)rain_drop_y[x], 0, 255, 45);       // бывшая голова — зелёная
            }
            rain_drop_y[x]++;
            if (rain_drop_y[x] >= 0 && rain_drop_y[x] < MATRIX_HEIGHT) {
                SetXY(x, (uint8_t)rain_drop_y[x], 160, 255, 180);    // новая голова — почти белая
            }
            if (rain_drop_y[x] >= MATRIX_HEIGHT + 2) {
                rain_drop_y[x] = (int8_t)(-(1 + (rand() % 10)));
                rain_speed_div[x] = (uint8_t)(1 + (rand() % 3));
            }
        }
    }
}

// --- Эффект: плавная плазма (лава-лампа) ---
static uint8_t plasma_t = 0;

void Effect_Plasma_Reset(void) {
    plasma_t = 0;
}

void Effect_Plasma(void) {
    plasma_t++;

    for (uint8_t y = 0; y < MATRIX_HEIGHT; y++) {
        for (uint8_t x = 0; x < MATRIX_WIDTH; x++) {
            uint8_t v1 = SIN64[(x * 3 + plasma_t) & 63];
            uint8_t v2 = SIN64[(y * 3 + (plasma_t >> 1)) & 63];
            uint8_t v3 = SIN64[((x + y) * 2 + plasma_t) & 63];
            uint8_t hue = (uint8_t)((v1 + v2 + v3) / 3);
            uint8_t r, g, b;
            HSV_to_RGB_Safe(hue, 255, 255, &r, &g, &b);
            SetXY(x, y, r, g, b);
        }
    }
}

// --- Таблица эффектов (перебор по кнопке B1) ---
// Effect_TestFill (диагностическая мигающая заливка) намеренно не в таблице —
// код оставлен, чтобы при необходимости быстро включить его обратно.
const Effect_t EFFECTS[] = {
    { Effect_Snowfall,     NULL,                       0 },
    { Effect_WaterRipples, Effect_WaterRipples_Reset,  0 },
    { Effect_FireWorms,    Effect_FireWorms_Reset,     0 },
    { Effect_TextUrra,     Effect_TextUrra_Reset,      0 },
    { Effect_Fireworks,    Effect_Fireworks_Reset,     0 },
    { Effect_AudioBars,    Effect_AudioBars_Reset,     1 },   // сам читает микрофон
    { Effect_Fireplace,    Effect_Fireplace_Reset,     0 },
    { Effect_MatrixRain,   Effect_MatrixRain_Reset,    0 },
    { Effect_Plasma,       Effect_Plasma_Reset,        0 }
};
const uint8_t EFFECT_COUNT = (uint8_t)(sizeof(EFFECTS) / sizeof(EFFECTS[0]));
