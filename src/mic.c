#include "mic.h"
#include "stm32f4xx_hal.h"

// --- KY-037: аналоговый выход A0 -> PA1 (ADC1_IN1) ---
#define MIC_GPIO_PORT     GPIOA
#define MIC_GPIO_PIN      GPIO_PIN_1
#define MIC_ADC_CHANNEL   ADC_CHANNEL_1

#define MIC_SAMPLES       80     // выборок на одно измерение (~0.6 мс)
#define MIC_NOISE_FLOOR   70     // порог фонового шума в единицах АЦП
#define MIC_TIMEOUT_MS    2      // таймаут опроса АЦП, мс

ADC_HandleTypeDef hadc1;

// Текущий порог срабатывания по громкости (меняется в режиме калибровки)
uint16_t g_mic_threshold = MIC_TRIGGER_LEVEL;

static float smooth_vol = 0.0f;  // огибающая громкости

void Mic_Init(void) {
    __HAL_RCC_ADC1_CLK_ENABLE();
    __HAL_RCC_GPIOA_CLK_ENABLE();

    // PA1 в аналоговый режим
    GPIO_InitTypeDef GPIO_InitStruct = {0};
    GPIO_InitStruct.Pin = MIC_GPIO_PIN;
    GPIO_InitStruct.Mode = GPIO_MODE_ANALOG;
    GPIO_InitStruct.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(MIC_GPIO_PORT, &GPIO_InitStruct);

    hadc1.Instance = ADC1;
    hadc1.Init.ClockPrescaler = ADC_CLOCK_SYNC_PCLK_DIV4;   // 84 / 4 = 21 МГц (макс. 36)
    hadc1.Init.Resolution = ADC_RESOLUTION_12B;
    hadc1.Init.ScanConvMode = DISABLE;
    hadc1.Init.ContinuousConvMode = DISABLE;
    hadc1.Init.DiscontinuousConvMode = DISABLE;
    hadc1.Init.ExternalTrigConvEdge = ADC_EXTERNALTRIGCONVEDGE_NONE;
    hadc1.Init.ExternalTrigConv = ADC_SOFTWARE_START;
    hadc1.Init.DataAlign = ADC_DATAALIGN_RIGHT;
    hadc1.Init.NbrOfConversion = 1;
    hadc1.Init.DMAContinuousRequests = DISABLE;
    hadc1.Init.EOCSelection = ADC_EOC_SINGLE_CONV;
    HAL_ADC_Init(&hadc1);

    Mic_SelectChannel();
}

// Переключить АЦП на канал микрофона: джойстик на время опроса осей
// переводит АЦП на PA4/PA5 и затем возвращает канал обратно.
void Mic_SelectChannel(void) {
    ADC_ChannelConfTypeDef sConfig = {0};
    sConfig.Channel = MIC_ADC_CHANNEL;
    sConfig.Rank = 1;
    sConfig.SamplingTime = ADC_SAMPLETIME_144CYCLES;        // ~7 мкс на выборку
    HAL_ADC_ConfigChannel(&hadc1, &sConfig);
}

uint16_t Mic_ReadRaw(void) {
    HAL_ADC_Start(&hadc1);
    if (HAL_ADC_PollForConversion(&hadc1, MIC_TIMEOUT_MS) == HAL_OK) {
        return (uint16_t)HAL_ADC_GetValue(&hadc1);
    }
    return 2048;  // середина шкалы при сбое
}

void Mic_Reset(void) {
    smooth_vol = 0.0f;
}

uint16_t Mic_GetVolume(void) {
    Mic_SelectChannel();   // канал мог быть переключён джойстиком

    uint16_t min_val = 4095;
    uint16_t max_val = 0;

    // Размах сигнала за серию выборок (ловит полуволну звука)
    for (uint8_t i = 0; i < MIC_SAMPLES; i++) {
        uint16_t val = Mic_ReadRaw();
        if (val < min_val) min_val = val;
        if (val > max_val) max_val = val;
    }

    uint16_t peak_to_peak = (max_val > min_val) ? (max_val - min_val) : 0;

    // Отсекаем фоновый шум
    if (peak_to_peak <= MIC_NOISE_FLOOR) {
        peak_to_peak = 0;
    } else {
        peak_to_peak -= MIC_NOISE_FLOOR;
    }

    // Огибающая: быстрая атака на хлопок, плавный спад
    float target = (float)peak_to_peak;
    if (target > smooth_vol) {
        smooth_vol = smooth_vol * 0.3f + target * 0.7f;
    } else {
        smooth_vol = smooth_vol * 0.85f + target * 0.15f;
    }

    return (uint16_t)smooth_vol;
}

// Громкость (единицы АЦП) -> высота столбика эквалайзера 0..MIC_BARS_MAX
uint8_t Mic_VolumeToBars(uint16_t vol) {
    uint32_t h = ((uint32_t)vol * MIC_EQ_SENSITIVITY) / ((uint32_t)MIC_LEVEL_DIV * 100U);
    if (h > MIC_BARS_MAX) h = MIC_BARS_MAX;
    return (uint8_t)h;
}
