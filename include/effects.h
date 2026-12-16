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

// Таблица эффектов и их количество (перебор по кнопке B1)
extern const Effect_t EFFECTS[];
extern const uint8_t EFFECT_COUNT;

#endif // EFFECTS_H
