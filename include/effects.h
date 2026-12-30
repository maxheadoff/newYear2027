#ifndef EFFECTS_H
#define EFFECTS_H

#include <stdint.h>

// Описание эффекта: шаг анимации и сброс его внутреннего состояния (reset может быть NULL)
typedef struct {
    void (*run)(void);
    void (*reset)(void);
} Effect_t;

// Эффект: новогодний снегопад
void Effect_Snowfall(void);

// --- Эффект: Круги на воде от падающих камней ---
void Effect_WaterRipples(void);
void Effect_WaterRipples_Reset(void);

// --- Эффект: бегущий огонь (червяки по 8 пикселей поднимаются по строкам) ---
void Effect_FireWorms(void);
void Effect_FireWorms_Reset(void);

// --- ДИАГНОСТИКА (временный эффект): статичная заливка + метки концов цепочки ---
void Effect_TestFill(void);

// Таблица эффектов и их количество (перебор по кнопке B1)
extern const Effect_t EFFECTS[];
extern const uint8_t EFFECT_COUNT;

#endif // EFFECTS_H
