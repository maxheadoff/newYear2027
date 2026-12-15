#include "matrix.h"
#include "effects.h"
#include <stdlib.h>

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

