#include "joystick.h"
#include "mic.h"          // Mic_SelectChannel() — вернуть АЦП на канал микрофона

extern ADC_HandleTypeDef hadc1;   // АЦП инициализируется в mic.c

// --- Состояние ---
static uint32_t last_axis_ms = 0;

static int8_t   x_dir = 0;        // текущее направление оси X (-1/0/+1)
static uint32_t x_next_ms = 0;    // когда разрешён следующий автоповтор
static int8_t   y_dir = 0;
static uint32_t y_next_ms = 0;

static uint8_t  btn_raw_prev = 0;        // последнее «сырое» состояние кнопки (1 = нажата)
static uint32_t btn_raw_change_ms = 0;   // когда «сырое» состояние изменилось
static uint8_t  btn_pressed = 0;         // состояние после антидребезга
static uint32_t btn_press_ms = 0;        // момент нажатия (для длинного)
static uint8_t  btn_long_fired = 0;      // длинное нажатие уже обработано

void Joystick_Init(void) {
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();

    GPIO_InitTypeDef GPIO_InitStruct = {0};

    // Оси — аналоговые входы без подтяжек
    GPIO_InitStruct.Pin = JOY_X_PIN | JOY_Y_PIN;
    GPIO_InitStruct.Mode = GPIO_MODE_ANALOG;
    GPIO_InitStruct.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(JOY_AXIS_PORT, &GPIO_InitStruct);

    // Кнопка — вход с подтяжкой (нажатие замыкает на GND)
    GPIO_InitStruct.Pin = JOY_SW_PIN;
    GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
    GPIO_InitStruct.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(JOY_SW_PORT, &GPIO_InitStruct);
}

// Одно измерение выбранного канала АЦП (переключаем канал перед чтением)
static uint16_t Joystick_ReadChannel(uint32_t channel) {
    ADC_ChannelConfTypeDef cfg = {0};
    cfg.Channel = channel;
    cfg.Rank = 1;
    cfg.SamplingTime = JOY_ADC_SAMPLETIME;
    HAL_ADC_ConfigChannel(&hadc1, &cfg);

    HAL_ADC_Start(&hadc1);
    if (HAL_ADC_PollForConversion(&hadc1, JOY_ADC_TIMEOUT_MS) == HAL_OK) {
        return (uint16_t)HAL_ADC_GetValue(&hadc1);
    }
    return 2048;   // середина шкалы при сбое
}

// Ось: первое срабатывание сразу, дальше — автоповтор раз в JOY_AUTOREPEAT_MS.
// Гистерезис: выход из мёртвой зоны только по крайнему порогу (700 / 3400),
// возврат в нейтраль — только при попадании в центр (JOY_CENTER_MIN..JOY_CENTER_MAX).
static Joystick_Event_t Joystick_AxisEvent(uint16_t value, uint32_t now,
                                           int8_t *dir_state, uint32_t *next_ms,
                                           Joystick_Event_t ev_low, Joystick_Event_t ev_high) {
    int8_t dir = *dir_state;

    if (dir == 0) {
        if (value < JOY_TRIGGER_LOW) {
            dir = -1;
        } else if (value > JOY_TRIGGER_HIGH) {
            dir = +1;
        }
    } else if (dir < 0) {
        if (value >= JOY_CENTER_MIN) {
            dir = (value > JOY_TRIGGER_HIGH) ? +1 : 0;
        }
    } else {
        if (value <= JOY_CENTER_MAX) {
            dir = (value < JOY_TRIGGER_LOW) ? -1 : 0;
        }
    }

    Joystick_Event_t ev = JOY_EVENT_NONE;

    if (dir != 0) {
        // Новое отклонение — срабатываем сразу; удержание — по таймеру автоповтора
        if (dir != *dir_state || (int32_t)(now - *next_ms) >= 0) {
            ev = (dir < 0) ? ev_low : ev_high;
            *next_ms = now + JOY_AUTOREPEAT_MS;
        }
    }

    *dir_state = dir;
    return ev;
}

// Кнопка: короткое нажатие — переключение режима Y, длинное — вкл/выкл микрофона
static Joystick_Event_t Joystick_ButtonEvent(uint32_t now) {
    uint8_t raw = (HAL_GPIO_ReadPin(JOY_SW_PORT, JOY_SW_PIN) == GPIO_PIN_RESET) ? 1 : 0;

    if (raw != btn_raw_prev) {
        btn_raw_prev = raw;
        btn_raw_change_ms = now;
    }

    // Принимаем состояние, только если оно держится дольше антидребезга
    if ((now - btn_raw_change_ms) >= JOY_BTN_DEBOUNCE_MS && raw != btn_pressed) {
        btn_pressed = raw;
        if (btn_pressed) {
            btn_press_ms = now;
            btn_long_fired = 0;
        } else if (!btn_long_fired) {
            return JOY_EVENT_MODE_TOGGLE;   // короткое нажатие
        }
    }

    // Долгое нажатие — срабатывает, не дожидаясь отпускания
    if (btn_pressed && !btn_long_fired && (now - btn_press_ms) >= JOY_BTN_LONGPRESS_MS) {
        btn_long_fired = 1;
        return JOY_EVENT_MIC_TOGGLE;
    }

    return JOY_EVENT_NONE;
}

Joystick_Event_t Joystick_Update(void) {
    uint32_t now = HAL_GetTick();
    Joystick_Event_t ev = JOY_EVENT_NONE;

    // --- Оси: опрашиваем АЦП не чаще JOY_POLL_INTERVAL_MS ---
    if ((now - last_axis_ms) >= JOY_POLL_INTERVAL_MS) {
        last_axis_ms = now;

        uint16_t vrx = Joystick_ReadChannel(JOY_X_CHANNEL);
        uint16_t vry = Joystick_ReadChannel(JOY_Y_CHANNEL);

        Mic_SelectChannel();   // возвращаем АЦП на канал микрофона

        Joystick_Event_t ev_x = Joystick_AxisEvent(vrx, now, &x_dir, &x_next_ms,
                                                   JOY_EVENT_PREV_EFFECT, JOY_EVENT_NEXT_EFFECT);
        Joystick_Event_t ev_y = Joystick_AxisEvent(vry, now, &y_dir, &y_next_ms,
                                                   JOY_EVENT_DEC, JOY_EVENT_INC);

        ev = (ev_x != JOY_EVENT_NONE) ? ev_x : ev_y;
    }

    // --- Кнопка: приоритет выше осей ---
    Joystick_Event_t btn_ev = Joystick_ButtonEvent(now);
    if (btn_ev != JOY_EVENT_NONE) {
        ev = btn_ev;
    }

    return ev;
}
