#include "stm32f4xx_hal.h"
#include <stdlib.h>
#include <string.h>

#include "matrix.h"
#include "effects.h"
#include "mic.h"
#include "joystick.h"

#define RESET_SLOTS   50  // Пауза > 50 мкс для фиксации цвета (50 * 1.25 мкс = 62.5 мкс)
#define DMA_BUF_LEN   (NUM_LEDS * 24 + RESET_SLOTS)

// Тайминги для таймера на 84 МГц (период ARR = 104 -> частота 800 кГц)
#define WS2812_1      71  // ~0.80 мкс (логическая 1)
#define WS2812_0      34  // ~0.40 мкс (логический 0)

#define MAX_CURRENT_MA      7000  // Лимит вашего БП в мА (например, 3 А)
#define LED_IDLE_MA         1     // Ток покоя 1 диода (~1 мА)
#define CHANNEL_MAX_MA      20    // Ток 1 канала R/G/B на максимуме (~20 мА)

// --- Кнопка KEY на Black Pill (PA0, нажатие замыкает на GND) ---
#define BTN_GPIO_PORT        GPIOA
#define BTN_PIN              GPIO_PIN_0

// --- Микрофон KY-037 (см. mic.c) ---
#define MIC_POLL_MS        8     // как часто слушаем микрофон, мс
#define MIC_COOLDOWN_MS    1000  // пауза после смены эффекта, мс
#define MIC_EQ_SILENCE_LEVEL 60    // ниже этой громкости — считаем, что звука нет
#define MIC_EQ_SILENCE_MS  60000UL // столько тишины — и эквалайзер уходит сам, мс

// --- Режимы оси Y джойстика (переключаются коротким нажатием SW) ---
#define Y_MODE_BRIGHTNESS    0    // Y меняет яркость
#define Y_MODE_SPEED         1    // Y меняет скорость анимации
#define Y_MODE_MIC_CALIB     2    // Y калибрует порог микрофона (экран — эквалайзер)
#define MIC_CALIB_TIMEOUT_MS 3500 // авто-выход из калибровки по бездействию, мс

// --- Глобальные переменные ---
TIM_HandleTypeDef htim1;
DMA_HandleTypeDef hdma_tim1_ch1;

uint8_t led_rgb[NUM_LEDS][3];     // Буфер цветов [индекс][R, G, B]
uint16_t pwm_dma_buf[DMA_BUF_LEN]; // Буфер скважности ШИМ для DMA
volatile uint8_t dma_busy = 0;     // Флаг занятости DMA

// Период кадра, мс — скорость анимации (меняется джойстиком по оси Y)
uint16_t effect_speed_ms = JOY_SPEED_DEFAULT;

// --- Прототипы функций ---
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_DMA_Init(void);
static void MX_TIM1_Init(void);
void WS2812_Show(uint8_t brightness);
static void Draw_MicCalibration(void);


uint16_t WS2812_CalcBrightnessScale(uint32_t max_ma) {
    uint32_t total_brightness = 0;

    for (uint16_t i = 0; i < NUM_LEDS; i++) {
        total_brightness += led_rgb[i][0] + led_rgb[i][1] + led_rgb[i][2];
    }

    uint32_t idle_ma = NUM_LEDS * LED_IDLE_MA;
    if (max_ma <= idle_ma) return 0;

    uint32_t active_ma = (total_brightness * CHANNEL_MAX_MA) / 255;
    uint32_t estimated_ma = idle_ma + active_ma;

    // Если укладываемся в лимит БП — возвращаем 256 (масштаб 1.0)
    if (estimated_ma <= max_ma) {
        return 256;
    }

    // Иначе вычисляем коэффициент сжатия (в долях от 256)
    uint32_t allowed_active_ma = max_ma - idle_ma;
    return (uint16_t)((allowed_active_ma * 256) / active_ma);
}

// --- Точка входа ---
int main(void) {
    HAL_Init();
    SystemClock_Config(); // 84 МГц

    MX_GPIO_Init();
    MX_DMA_Init();
    MX_TIM1_Init();
    Mic_Init();
    Joystick_Init();

    // Очищаем матрицу при старте
    memset(led_rgb, 0, sizeof(led_rgb));
    WS2812_Show(MAX_BRIGHTNESS);
    HAL_Delay(50);

    // --- Состояние управления ---
    uint8_t  effect_idx = 0;
    uint8_t  btn_was_down = 0;
    uint8_t  mic_enabled = 1;                 // реакция на звук (длинное нажатие SW)
    uint8_t  y_mode = Y_MODE_BRIGHTNESS;      // что меняет ось Y (см. Y_MODE_*)
    uint8_t  brightness = MAX_BRIGHTNESS;     // 0..MAX_BRIGHTNESS
    uint32_t last_frame_ms = HAL_GetTick();
    uint32_t last_mic_ms = 0;
    uint32_t mic_cooldown_till = 0;
    uint32_t last_cal_activity_ms = 0;        // последнее действие в калибровке микрофона
    uint32_t last_sound_ms = 0;               // когда микрофон последний раз слышал звук

    while (1) {
        uint32_t now = HAL_GetTick();
        int8_t effect_step = 0;

        // --- Джойстик (сам ограничивает частоту опроса АЦП) ---
        Joystick_Event_t ev = Joystick_Update();
        switch (ev) {
            case JOY_EVENT_PREV_EFFECT: effect_step = -1; break;
            case JOY_EVENT_NEXT_EFFECT: effect_step = +1; break;
            case JOY_EVENT_MODE_TOGGLE:
                y_mode = (uint8_t)((y_mode + 1) % 3);   // яркость -> скорость -> калибровка
                if (y_mode == Y_MODE_MIC_CALIB) {
                    last_cal_activity_ms = now;         // запустить таймер авто-выхода
                }
                break;
            case JOY_EVENT_MIC_TOGGLE:  mic_enabled ^= 1; break;
            case JOY_EVENT_INC:
            case JOY_EVENT_DEC: {
                int16_t dir = (ev == JOY_EVENT_INC) ? 1 : -1;
                if (y_mode == Y_MODE_BRIGHTNESS) {
                    int16_t v = (int16_t)brightness + dir * (int16_t)JOY_BRIGHTNESS_STEP;
                    if (v < 0) v = 0;
                    if (v > (int16_t)MAX_BRIGHTNESS) v = (int16_t)MAX_BRIGHTNESS;
                    brightness = (uint8_t)v;
                } else if (y_mode == Y_MODE_SPEED) {
                    int16_t v = (int16_t)effect_speed_ms + dir * (int16_t)JOY_SPEED_STEP;
                    if (v < (int16_t)JOY_SPEED_MIN) v = (int16_t)JOY_SPEED_MIN;
                    if (v > (int16_t)JOY_SPEED_MAX) v = (int16_t)JOY_SPEED_MAX;
                    effect_speed_ms = (uint16_t)v;
                } else {
                    // Калибровка микрофона: двигаем порог срабатывания
                    int16_t v = (int16_t)g_mic_threshold + dir * (int16_t)MIC_THRESH_STEP;
                    if (v < (int16_t)MIC_THRESH_MIN) v = (int16_t)MIC_THRESH_MIN;
                    if (v > (int16_t)MIC_THRESH_MAX) v = (int16_t)MIC_THRESH_MAX;
                    g_mic_threshold = (uint16_t)v;
                    last_cal_activity_ms = now;   // продлеваем пребывание в режиме
                }
                break;
            }
            default: break;
        }

        // --- Авто-выход из калибровки микрофона по бездействию ---
        if (y_mode == Y_MODE_MIC_CALIB && (now - last_cal_activity_ms) >= MIC_CALIB_TIMEOUT_MS) {
            y_mode = Y_MODE_BRIGHTNESS;
            memset(led_rgb, 0, sizeof(led_rgb));       // стереть кадр эквалайзера
            if (EFFECTS[effect_idx].reset) {
                EFFECTS[effect_idx].reset();           // эффект пойдёт заново
            }
            last_sound_ms = now;                       // отсчёт тишины — заново
        }

        // --- Кнопка KEY (PA0): следующий эффект ---
        uint8_t btn_down = (HAL_GPIO_ReadPin(BTN_GPIO_PORT, BTN_PIN) == GPIO_PIN_RESET);
        if (btn_down && !btn_was_down) {
            effect_step = +1;
        }
        btn_was_down = btn_down;

        // --- Микрофон: слушаем, если включён, раз в MIC_POLL_MS.
        // Хлопком не переключаем, если активен эффект-эквалайзер
        // или идёт калибровка порога ---
        if (mic_enabled && !EFFECTS[effect_idx].uses_mic && y_mode != Y_MODE_MIC_CALIB &&
            (now - last_mic_ms) >= MIC_POLL_MS) {
            last_mic_ms = now;
            if (Mic_GetVolume() >= g_mic_threshold && (int32_t)(now - mic_cooldown_till) >= 0) {
                effect_step = +1;
                mic_cooldown_till = now + MIC_COOLDOWN_MS;
            }
        }

        // --- Эффект, который сам слушает микрофон (эквалайзер): если звука нет
        // дольше MIC_EQ_SILENCE_MS, уходим на следующий эффект ---
        if (EFFECTS[effect_idx].uses_mic && y_mode != Y_MODE_MIC_CALIB &&
            (now - last_mic_ms) >= MIC_POLL_MS) {
            last_mic_ms = now;
            if (Mic_GetVolume() >= MIC_EQ_SILENCE_LEVEL) {
                last_sound_ms = now;                    // звук есть — продлеваем
            } else if ((now - last_sound_ms) >= MIC_EQ_SILENCE_MS) {
                effect_step = +1;                       // тишина — меняем эффект
            }
        }

        // --- Смена эффекта ---
        if (effect_step != 0) {
            int16_t next = (int16_t)effect_idx + effect_step;
            if (next < 0) next += EFFECT_COUNT;
            effect_idx = (uint8_t)(next % EFFECT_COUNT);

            memset(led_rgb, 0, sizeof(led_rgb)); // стираем кадр предыдущего эффекта
            if (EFFECTS[effect_idx].reset) {
                EFFECTS[effect_idx].reset();
            }
            mic_cooldown_till = now + MIC_COOLDOWN_MS;   // после смены микрофон молчит
            last_sound_ms = now;                         // отсчёт тишины заново
        }

        // --- Кадр раз в effect_speed_ms: эффект или эквалайзер калибровки ---
        if ((now - last_frame_ms) >= effect_speed_ms) {
            last_frame_ms = now;
            if (y_mode == Y_MODE_MIC_CALIB) {
                Draw_MicCalibration();
            } else {
                EFFECTS[effect_idx].run();
            }
            WS2812_Show(brightness);
        }

        HAL_Delay(1);   // шаг планировщика, 1 мс
    }
}

// --- Эквалайзер с курсором порога: рисуется вместо эффекта в режиме калибровки ---
static void Draw_MicCalibration(void) {
    memset(led_rgb, 0, sizeof(led_rgb));

    uint16_t vol = Mic_GetVolume();

    // Порог в строках эквалайзера: 1..16 (16 — верхняя строка)
    uint8_t thresh_h = Mic_VolumeToBars(g_mic_threshold);
    if (thresh_h < 1) thresh_h = 1;

    // Текущая громкость в строках
    uint8_t vol_h = Mic_VolumeToBars(vol);

    for (uint8_t x = 0; x < MATRIX_WIDTH; x++) {
        // Столбики чуть ниже к краям, как в эффекте-эквалайзере
        uint8_t dist = (x < 8) ? (uint8_t)(7 - x) : (uint8_t)(x - 8);
        int16_t h = (int16_t)vol_h - (int16_t)(dist / 2) + ((rand() % 3) - 1);
        if (h < 0) h = 0;
        if (h > MATRIX_HEIGHT) h = MATRIX_HEIGHT;

        for (uint8_t i = 0; i < (uint8_t)h; i++) {
            uint8_t y = (uint8_t)(MATRIX_HEIGHT - 1 - i);   // 0 — нижний пиксель столбика
            if (i < thresh_h) {
                WS2812_SetPixel(x, y, 0, 180, 40);          // ниже порога — зелёный
            } else {
                WS2812_SetPixel(x, y, 255, 80, 0);          // выше порога — оранжево-красный
            }
        }
    }

    // Горизонтальная линия-курсор на высоте порога
    uint8_t y_cursor = (uint8_t)(MATRIX_HEIGHT - thresh_h);
    if (vol >= g_mic_threshold) {
        // Громкость пересекла порог — вспышка белым
        for (uint8_t x = 0; x < MATRIX_WIDTH; x++) {
            WS2812_SetPixel(x, y_cursor, 220, 255, 255);
        }
    } else {
        for (uint8_t x = 0; x < MATRIX_WIDTH; x++) {
            WS2812_SetPixel(x, y_cursor, 0, 120, 255);
        }
    }
}

// --- Маппинг координат X, Y (змейка) и запись цвета ---
void WS2812_SetPixel(uint8_t x, uint8_t y, uint8_t r, uint8_t g, uint8_t b) {
    if (x >= MATRIX_WIDTH || y >= MATRIX_HEIGHT) return;

    uint16_t idx;
    if (y % 2 == 0) {
        idx = (y * MATRIX_WIDTH) + x;
    } else {
        idx = (y * MATRIX_WIDTH) + (MATRIX_WIDTH - 1 - x);
    }

    led_rgb[idx][0] = r;
    led_rgb[idx][1] = g;
    led_rgb[idx][2] = b;
}

// --- Формирование буфера DMA и запуск отправки ---
void WS2812_Show(uint8_t brightness) {
    // Ждем завершения предыдущей отправки, если она еще идет
    while (dma_busy);

    // Масштаб: ограничение по току БП (256 = 1.0), затем пользовательская яркость
    uint32_t scale = WS2812_CalcBrightnessScale(MAX_CURRENT_MA);
    scale = (scale * brightness) / 255U;

    uint32_t buf_idx = 0;
    for (uint16_t i = 0; i < NUM_LEDS; i++) {
        // WS2812B принимает цвета в порядке G -> R -> B (старшим битом вперед)
        uint8_t grb[3] = {
            (uint8_t)((led_rgb[i][1] * scale) >> 8),
            (uint8_t)((led_rgb[i][0] * scale) >> 8),
            (uint8_t)((led_rgb[i][2] * scale) >> 8)
        };

        for (uint8_t c = 0; c < 3; c++) {
            for (int8_t bit = 7; bit >= 0; bit--) {
                if (grb[c] & (1 << bit)) {
                    pwm_dma_buf[buf_idx++] = WS2812_1;
                } else {
                    pwm_dma_buf[buf_idx++] = WS2812_0;
                }
            }
        }
    }

    // Заполняем хвост нулями для сигнала Reset
    for (uint16_t i = 0; i < RESET_SLOTS; i++) {
        pwm_dma_buf[buf_idx++] = 0;
    }

    dma_busy = 1;
    HAL_TIM_PWM_Start_DMA(&htim1, TIM_CHANNEL_1, (uint32_t *)pwm_dma_buf, DMA_BUF_LEN);
}

// --- Колбэк завершения передачи DMA ---
void HAL_TIM_PWM_PulseFinishedCallback(TIM_HandleTypeDef *htim) {
    if (htim->Instance == TIM1) {
        HAL_TIM_PWM_Stop_DMA(&htim1, TIM_CHANNEL_1);
        dma_busy = 0;
    }
}

// ============================================================================
// НИЗКОУРОВНЕВАЯ ИНИЦИАЛИЗАЦИЯ ПЕРИФЕРИИ (RCC, GPIO, DMA, TIM1)
// ============================================================================

void SystemClock_Config(void) {
    RCC_OscInitTypeDef RCC_OscInitStruct = {0};
    RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

    __HAL_RCC_PWR_CLK_ENABLE();
    __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

    // Основной вариант: внешний кварц 25 МГц (Black Pill) -> 84 МГц SYSCLK.
    // 25 / 25 = 1 МГц; * 336 = 336 МГц; / 4 = 84 МГц; / 7 = 48 МГц для USB.
    // Кварц, в отличие от внутреннего RC (HSI), не реагирует на пульсации питания.
    RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
    RCC_OscInitStruct.HSEState = RCC_HSE_ON;
    RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
    RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
    RCC_OscInitStruct.PLL.PLLM = 25;
    RCC_OscInitStruct.PLL.PLLN = 336;
    RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV4;
    RCC_OscInitStruct.PLL.PLLQ = 7;

    if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK) {
        // Кварц не запустился — откат на HSI, но с тем же итогом 84 МГц
        RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI;
        RCC_OscInitStruct.HSIState = RCC_HSI_ON;
        RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
        RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
        RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSI;
        RCC_OscInitStruct.PLL.PLLM = 8;
        RCC_OscInitStruct.PLL.PLLN = 168;
        RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV4;
        RCC_OscInitStruct.PLL.PLLQ = 7;
        HAL_RCC_OscConfig(&RCC_OscInitStruct);
    }

    RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK |
                                  RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;  // 84 МГц
    RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV2;   // 42 МГц (максимум для F401)
    RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;   // 84 МГц (TIM1 сидит на APB2!)
    HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_2);
}

static void MX_GPIO_Init(void) {
    GPIO_InitTypeDef GPIO_InitStruct = {0};

    __HAL_RCC_GPIOA_CLK_ENABLE();

    // Настройка PA8 как альтернативной функции TIM1_CH1
    GPIO_InitStruct.Pin = GPIO_PIN_8;
    GPIO_InitStruct.Mode = GPIO_MODE_AF_PP;
    GPIO_InitStruct.Pull = GPIO_NOPULL;
    GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    GPIO_InitStruct.Alternate = GPIO_AF1_TIM1;
    HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

    // Кнопка KEY (PA0) на Black Pill: вход с внутренней подтяжкой к питанию
    GPIO_InitStruct.Pin = BTN_PIN;
    GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
    GPIO_InitStruct.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(BTN_GPIO_PORT, &GPIO_InitStruct);
}

static void MX_DMA_Init(void) {
    __HAL_RCC_DMA2_CLK_ENABLE();

    // Настройка прерывания DMA2 Stream 1 (TIM1_CH1)
    HAL_NVIC_SetPriority(DMA2_Stream1_IRQn, 0, 0);
    HAL_NVIC_EnableIRQ(DMA2_Stream1_IRQn);
}

static void MX_TIM1_Init(void) {
    __HAL_RCC_TIM1_CLK_ENABLE();

    TIM_OC_InitTypeDef sConfigOC = {0};

    htim1.Instance = TIM1;
    htim1.Init.Prescaler = 0;
    htim1.Init.CounterMode = TIM_COUNTERMODE_UP;
    htim1.Init.Period = 104; // 84 МГц / (104 + 1) = 800 кГц
    htim1.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
    htim1.Init.RepetitionCounter = 0;
    htim1.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
    HAL_TIM_PWM_Init(&htim1);

    // Привязка DMA2 Stream 1 Channel 6 к TIM1_CH1
    hdma_tim1_ch1.Instance = DMA2_Stream1;
    hdma_tim1_ch1.Init.Channel = DMA_CHANNEL_6;
    hdma_tim1_ch1.Init.Direction = DMA_MEMORY_TO_PERIPH;
    hdma_tim1_ch1.Init.PeriphInc = DMA_PINC_DISABLE;
    hdma_tim1_ch1.Init.MemInc = DMA_MINC_ENABLE;
    hdma_tim1_ch1.Init.PeriphDataAlignment = DMA_PDATAALIGN_HALFWORD;
    hdma_tim1_ch1.Init.MemDataAlignment = DMA_MDATAALIGN_HALFWORD;
    hdma_tim1_ch1.Init.Mode = DMA_NORMAL;
    hdma_tim1_ch1.Init.Priority = DMA_PRIORITY_HIGH;
    hdma_tim1_ch1.Init.FIFOMode = DMA_FIFOMODE_DISABLE;
    HAL_DMA_Init(&hdma_tim1_ch1);

    __HAL_LINKDMA(&htim1, hdma[TIM_DMA_ID_CC1], hdma_tim1_ch1);

    // Настройка канала ШИМ
    sConfigOC.OCMode = TIM_OCMODE_PWM1;
    sConfigOC.Pulse = 0;
    sConfigOC.OCPolarity = TIM_OCPOLARITY_HIGH;
    sConfigOC.OCNPolarity = TIM_OCNPOLARITY_HIGH;
    sConfigOC.OCFastMode = TIM_OCFAST_DISABLE;
    sConfigOC.OCIdleState = TIM_OCIDLESTATE_RESET;
    sConfigOC.OCNIdleState = TIM_OCNIDLESTATE_RESET;
    HAL_TIM_PWM_ConfigChannel(&htim1, &sConfigOC, TIM_CHANNEL_1);
}

// --- Обработчики системных прерываний ---
void SysTick_Handler(void) {
    HAL_IncTick();
}

void DMA2_Stream1_IRQHandler(void) {
    HAL_DMA_IRQHandler(&hdma_tim1_ch1);
}