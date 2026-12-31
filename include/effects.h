#ifndef EFFECTS_H
#define EFFECTS_H

#include <stdint.h>

// Описание эффекта: шаг анимации, сброс состояния и признак работы с микрофоном
typedef struct {
    void (*run)(void);
    void (*reset)(void);
    uint8_t uses_mic;   // 1 — эффект сам читает микрофон: хлопок его не переключает
} Effect_t;

// Эффект: новогодний снегопад
void Effect_Snowfall(void);

// --- Эффект: Круги на воде от падающих камней ---
void Effect_WaterRipples(void);
void Effect_WaterRipples_Reset(void);

// --- Эффект: бегущий огонь (червяки по 8 пикселей поднимаются по строкам) ---
void Effect_FireWorms(void);
void Effect_FireWorms_Reset(void);

// --- Эффект: надпись «УРРРА!» — буквы вырастают из точки и краснеют ---
void Effect_TextUrra(void);
void Effect_TextUrra_Reset(void);

// --- Эффект: новогодний салют (залпы по таймеру) ---
void Effect_Fireworks(void);
void Effect_Fireworks_Reset(void);

// --- Эффект: эквалайзер по уровню с микрофона ---
void Effect_AudioBars(void);
void Effect_AudioBars_Reset(void);

// --- Эффект: уютный камин с искрами ---
void Effect_Fireplace(void);
void Effect_Fireplace_Reset(void);

// --- Эффект: цифровой дождь «Матрица» ---
void Effect_MatrixRain(void);
void Effect_MatrixRain_Reset(void);

// --- Эффект: плавная плазма (лава-лампа) ---
void Effect_Plasma(void);
void Effect_Plasma_Reset(void);

// Период кадра, мс (задаётся джойстиком по оси Y).
// Эффекты используют его как скорость анимации.
extern uint16_t effect_speed_ms;

// --- ДИАГНОСТИКА (временный эффект): статичная заливка + метки концов цепочки ---
void Effect_TestFill(void);

// Таблица эффектов и их количество (перебор по кнопке B1)
extern const Effect_t EFFECTS[];
extern const uint8_t EFFECT_COUNT;

#endif // EFFECTS_H
