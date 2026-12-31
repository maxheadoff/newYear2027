#ifndef JOYSTICK_H
#define JOYSTICK_H

#include "stm32f4xx_hal.h"
#include <stdint.h>

// --- KY-023 (джойстик) ---
// VRx -> PA4 (ADC1_IN4), VRy -> PA5 (ADC1_IN5), SW -> PB12 (нажатие замыкает на GND)
// Питание модуля: строго 3V3.

#define JOY_AXIS_PORT          GPIOA
#define JOY_X_PIN              GPIO_PIN_4
#define JOY_Y_PIN              GPIO_PIN_5
#define JOY_X_CHANNEL          ADC_CHANNEL_4
#define JOY_Y_CHANNEL          ADC_CHANNEL_5

#define JOY_SW_PORT            GPIOB
#define JOY_SW_PIN             GPIO_PIN_12

// --- Пороги АЦП (12 бит, центр ~2048) ---
#define JOY_CENTER_MIN         1400U  // мёртвая зона: нижняя граница
#define JOY_CENTER_MAX         2700U  // мёртвая зона: верхняя граница
#define JOY_TRIGGER_LOW         700U  // < порога — влево / вниз
#define JOY_TRIGGER_HIGH       3400U  // > порога — вправо / вверх

// --- Тайминги, мс ---
#define JOY_POLL_INTERVAL_MS     35U  // период опроса осей
#define JOY_AUTOREPEAT_MS       350U  // автоповтор при удержании в крайнем положении
#define JOY_BTN_DEBOUNCE_MS      50U  // антидребезг кнопки
#define JOY_BTN_LONGPRESS_MS    800U  // длинное нажатие
#define JOY_ADC_TIMEOUT_MS        2U  // таймаут опроса АЦП

// --- АЦП и шаги регулировки ---
#define JOY_ADC_SAMPLETIME      ADC_SAMPLETIME_84CYCLES
#define JOY_BRIGHTNESS_STEP      16U  // шаг яркости (0..MAX_BRIGHTNESS)
#define JOY_SPEED_STEP            5U  // шаг периода кадра, мс
#define JOY_SPEED_MIN            20U  // самый быстрый кадр
#define JOY_SPEED_MAX           200U  // самый медленный кадр
#define JOY_SPEED_DEFAULT        65U  // период кадра по умолчанию
#define MAX_BRIGHTNESS          200U  // предел яркости (защита БП 7 А)

// События, которые возвращает Joystick_Update()
typedef enum {
    JOY_EVENT_NONE = 0,
    JOY_EVENT_PREV_EFFECT,   // X влево  — предыдущий эффект
    JOY_EVENT_NEXT_EFFECT,   // X вправо — следующий эффект
    JOY_EVENT_INC,           // Y вверх  — увеличить параметр
    JOY_EVENT_DEC,           // Y вниз   — уменьшить параметр
    JOY_EVENT_MODE_TOGGLE,   // короткое нажатие SW — яркость/скорость
    JOY_EVENT_MIC_TOGGLE     // длинное нажатие SW  — микрофон вкл/выкл
} Joystick_Event_t;

// Инициализация пинов джойстика. Требует, чтобы Mic_Init() уже инициализировал ADC1.
void Joystick_Init(void);

// Неблокирующий опрос. Внутри сам ограничивает частоту чтения АЦП (JOY_POLL_INTERVAL_MS)
// и подавляет дребезг кнопки. Вызывать как можно чаще (раз в 1-2 мс).
Joystick_Event_t Joystick_Update(void);

#endif // JOYSTICK_H
