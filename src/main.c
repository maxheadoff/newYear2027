#include "stm32f4xx_hal.h"
#include <stdlib.h>
#include <string.h>

#include "matrix.h"
#include "effects.h"
#include "mic.h"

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
#define MIC_LISTEN_WINDOWS   8   // сколько раз за кадр измеряем громкость
#define MIC_LISTEN_STEP_MS   7   // пауза между измерениями, мс (8 * 7 = 56 мс)
#define MIC_COOLDOWN_FRAMES  14  // ~1 с: не реагировать на звук после переключения

// --- Глобальные переменные ---
TIM_HandleTypeDef htim1;
DMA_HandleTypeDef hdma_tim1_ch1;

uint8_t led_rgb[NUM_LEDS][3];     // Буфер цветов [индекс][R, G, B]
uint16_t pwm_dma_buf[DMA_BUF_LEN]; // Буфер скважности ШИМ для DMA
volatile uint8_t dma_busy = 0;     // Флаг занятости DMA

// --- Прототипы функций ---
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_DMA_Init(void);
static void MX_TIM1_Init(void);
void WS2812_Show(void);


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

    // Очищаем матрицу при старте
    memset(led_rgb, 0, sizeof(led_rgb));
    WS2812_Show();
    HAL_Delay(50);

    // EFFECTS[] инициализирована статически (см. effects.c), здесь только выбор активного эффекта
    uint8_t effect_idx = 0;
    uint8_t btn_was_down = 0;
    uint8_t mic_cooldown = 0;   // кадры, в течение которых микрофон игнорируется
    uint8_t mic_triggered = 0;  // звук попросил переключить эффект

    while (1) {
        // Опрос кнопки B1 раз в кадр (~65 мс) — такой шаг сам подавляет дребезг
        uint8_t btn_down = (HAL_GPIO_ReadPin(BTN_GPIO_PORT, BTN_PIN) == GPIO_PIN_RESET);

        if ((btn_down && !btn_was_down) || mic_triggered) {
            effect_idx = (effect_idx + 1) % EFFECT_COUNT;
            memset(led_rgb, 0, sizeof(led_rgb)); // стираем кадр предыдущего эффекта
            if (EFFECTS[effect_idx].reset) {
                EFFECTS[effect_idx].reset();
            }
            mic_cooldown = MIC_COOLDOWN_FRAMES;  // после смены эффекта микрофон молчит
        }
        btn_was_down = btn_down;
        mic_triggered = 0;

        EFFECTS[effect_idx].run();
        WS2812_Show();

        // Пауза кадра: слушаем микрофон (8 окон по ~1 мс с шагом 7 мс)
        uint16_t mic_level = 0;
        for (uint8_t i = 0; i < MIC_LISTEN_WINDOWS; i++) {
            uint16_t v = Mic_GetVolume();
            if (v > mic_level) mic_level = v;
            HAL_Delay(MIC_LISTEN_STEP_MS);
        }

        if (mic_cooldown > 0) {
            mic_cooldown--;
        } else if (mic_level >= MIC_TRIGGER_LEVEL) {
            mic_triggered = 1;                   // переключимся в начале следующего кадра
            mic_cooldown = MIC_COOLDOWN_FRAMES;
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
void WS2812_Show(void) {
    // Ждем завершения предыдущей отправки, если она еще идет
    while (dma_busy);

    // Масштаб яркости кадра по бюджету тока блока питания (256 = 1.0)
    uint16_t scale = WS2812_CalcBrightnessScale(MAX_CURRENT_MA);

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