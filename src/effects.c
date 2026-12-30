#include "matrix.h"
#include "effects.h"
#include <stdlib.h>
#include <math.h>
#include <stdbool.h>
#include <string.h>

// --- Эффект: Новогодний снегопад ---
void Effect_Snowfall(void) {
    // 1. Плавное затухание всех пикселей (создает красивый шлейф)
    for (uint16_t i = 0; i < NUM_LEDS; i++) {
        led_rgb[i][0] = (led_rgb[i][0] * 180) >> 8; // ~70% от предыдущей яркости
        led_rgb[i][1] = (led_rgb[i][1] * 180) >> 8;
        led_rgb[i][2] = (led_rgb[i][2] * 185) >> 8; // Синий гаснет чуть медленнее (холодный оттенок)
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

// --- Таблица эффектов (перебор по кнопке B1) ---
// Effect_TestFill (диагностическая мигающая заливка) намеренно не в таблице —
// код оставлен, чтобы при необходимости быстро включить его обратно.
const Effect_t EFFECTS[] = {
    { Effect_Snowfall,     NULL },
    { Effect_WaterRipples, Effect_WaterRipples_Reset },
    { Effect_FireWorms,    Effect_FireWorms_Reset }
};
const uint8_t EFFECT_COUNT = (uint8_t)(sizeof(EFFECTS) / sizeof(EFFECTS[0]));
