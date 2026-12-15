#ifndef MATRIX_H
#define MATRIX_H

#include <stdint.h>

// --- Настройки матрицы ---
#define MATRIX_WIDTH  16
#define MATRIX_HEIGHT 16
#define NUM_LEDS      (MATRIX_WIDTH * MATRIX_HEIGHT)

// Буфер цветов [индекс][R, G, B]
extern uint8_t led_rgb[NUM_LEDS][3];

// Запись цвета в пиксель с учётом змейки
void WS2812_SetPixel(uint8_t x, uint8_t y, uint8_t r, uint8_t g, uint8_t b);

#endif // MATRIX_H
