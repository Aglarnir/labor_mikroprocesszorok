/*
 * environment_monitor.c
 *
 * Miniproject: intelligent room/environment monitor.
 *
 * Reused laboratory topics:
 *   - I2C environmental sensors
 *   - ADC measurement of three potentiometers
 *   - moving average filtering
 *   - GPIO LED status indication
 *   - OLED user interface
 */

#include "environment_monitor.h"
#include "adc.h"
#include "i2c.h"
#include "OLED.h"
#include "light_sensor.h"
#include "temperature_sensor.h"
#include "humidity_sensor.h"
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>

#define POT_AVG_SAMPLES          16U
#define ADC_MAX_VALUE            4095.0f
#define ADC_UPDATE_MS            20U
#define SENSOR_UPDATE_MS         300U
#define DISPLAY_UPDATE_MS        300U
#define ERROR_BLINK_MS           500U

#define TEMP_LIMIT_MIN_C         15.0f
#define TEMP_LIMIT_MAX_C         35.0f
#define HUM_LIMIT_MIN_PERCENT    30.0f
#define HUM_LIMIT_MAX_PERCENT    90.0f
#define LIGHT_LIMIT_MAX_LUX      1000.0f
#define TEMP_WARNING_MARGIN_C         2.0f
#define HUM_WARNING_MARGIN_PERCENT    5.0f
#define LIGHT_WARNING_MARGIN_LUX      100.0f

#define BUTTON_DEBOUNCE_MS       150U

typedef enum
{
  SCREEN_OVERVIEW = 0,
  SCREEN_TEMPERATURE,
  SCREEN_HUMIDITY,
  SCREEN_LIGHT,
  SCREEN_COUNT
} DisplayScreen_TypeDef;

typedef struct
{
  uint16_t values[POT_AVG_SAMPLES];
  uint32_t sum;
  uint8_t index;
  bool initialized;
} MovingAverage_TypeDef;

static MovingAverage_TypeDef pot_temp_avg;
static MovingAverage_TypeDef pot_hum_avg;
static MovingAverage_TypeDef pot_light_avg;

static uint16_t pot_temp_raw;
static uint16_t pot_hum_raw;
static uint16_t pot_light_raw;

static float temperature_c;
static float humidity_percent;
static float hih_temperature_c;
static float light_lux;

static float temp_limit_c;
static float humidity_limit_percent;
static float light_limit_lux;

static bool temperature_sensor_ok;
static bool humidity_sensor_ok;
static bool light_sensor_ok;

static bool temp_alarm;
static bool hum_alarm;
static bool light_alarm;

static bool temp_warning;
static bool hum_warning;
static bool light_warning;

static uint32_t adc_time;
static uint32_t sensor_time;
static uint32_t display_time;
static uint32_t error_blink_time;
static bool error_blink_state;

static DisplayScreen_TypeDef current_screen;

static bool button_left_prev;
static bool button_right_prev;
static bool button_middle_prev;

static uint32_t button_last_time;

/* Private function prototypes */
static void DrawOverview(void);
static void DrawTemperatureScreen(void);
static void DrawHumidityScreen(void);
static void DrawLightScreen(void);
static void DrawDisplay(void);
static void HandleDisplayButtons(void);
static void UpdateAlarmStates(void);

static uint16_t MovingAverage_Update(MovingAverage_TypeDef *avg, uint16_t new_value)
{
  if (avg->initialized == false)
  {
    avg->sum = 0;
    for (uint32_t i = 0; i < POT_AVG_SAMPLES; i++)
    {
      avg->values[i] = new_value;
      avg->sum += new_value;
    }
    avg->index = 0;
    avg->initialized = true;
  }
  else
  {
    avg->sum -= avg->values[avg->index];
    avg->values[avg->index] = new_value;
    avg->sum += new_value;
    avg->index++;
    if (avg->index >= POT_AVG_SAMPLES)
    {
      avg->index = 0;
    }
  }

  return (uint16_t)(avg->sum / POT_AVG_SAMPLES);
}

static HAL_StatusTypeDef ReadPotentiometers(uint16_t *temp_adc, uint16_t *hum_adc, uint16_t *light_adc)
{
  HAL_StatusTypeDef status;

  status = HAL_ADC_Start(&hadc1);
  if (status != HAL_OK)
  {
    return status;
  }

  status = HAL_ADC_PollForConversion(&hadc1, 20);
  if (status != HAL_OK)
  {
    HAL_ADC_Stop(&hadc1);
    return status;
  }
  *temp_adc = (uint16_t)HAL_ADC_GetValue(&hadc1);

  status = HAL_ADC_PollForConversion(&hadc1, 20);
  if (status != HAL_OK)
  {
    HAL_ADC_Stop(&hadc1);
    return status;
  }
  *hum_adc = (uint16_t)HAL_ADC_GetValue(&hadc1);

  status = HAL_ADC_PollForConversion(&hadc1, 20);
  if (status != HAL_OK)
  {
    HAL_ADC_Stop(&hadc1);
    return status;
  }
  *light_adc = (uint16_t)HAL_ADC_GetValue(&hadc1);

  return HAL_ADC_Stop(&hadc1);
}

static float MapFloat(uint16_t adc, float min_value, float max_value)
{
  return min_value + (((float)adc / ADC_MAX_VALUE) * (max_value - min_value));
}

static void FormatFloat1(char *buffer, size_t buffer_size, float value)
{
  int32_t scaled;
  int32_t whole;
  int32_t fractional;

  if (value >= 0.0f)
  {
    scaled = (int32_t)(value * 10.0f + 0.5f);
  }
  else
  {
    scaled = (int32_t)(value * 10.0f - 0.5f);
  }

  whole = scaled / 10;
  fractional = scaled % 10;
  if (fractional < 0)
  {
    fractional = -fractional;
  }

  if (scaled < 0 && whole == 0)
  {
    snprintf(buffer, buffer_size, "-0.%ld", (long)fractional);
  }
  else
  {
    snprintf(buffer, buffer_size, "%ld.%ld", (long)whole, (long)fractional);
  }
}

static bool LightSensor_DetectAndInit(void)
{
  const uint8_t addresses[] =
  {
    LightSensor_ADDR_GND,
    LightSensor_ADDR_FLOAT,
    LightSensor_ADDR_VDD
  };

  for (uint32_t i = 0; i < (sizeof(addresses) / sizeof(addresses[0])); i++)
  {
    if (HAL_I2C_IsDeviceReady(&hi2c1, addresses[i], 2, 20) == HAL_OK)
    {
      LightSensor_SetAddress(addresses[i]);
      if (LightSensor_SetPowerState(LightSensor_POWER_ON) == HAL_OK &&
          LightSensor_SetGain(LightSensor_GAIN_16X) == HAL_OK &&
          LightSensor_SetIntegrationTime(LightSensor_INTEG_101m) == HAL_OK)
      {
        HAL_Delay(120);
        return true;
      }
    }
  }

  return false;
}

static void UpdateAlarmStates(void)
{
  /* ALARM states */
  temp_alarm =
      temperature_sensor_ok &&
      (temperature_c > temp_limit_c);

  hum_alarm =
      humidity_sensor_ok &&
      (humidity_percent > humidity_limit_percent);

  light_alarm =
      light_sensor_ok &&
      (light_lux < light_limit_lux);


  /* WARNING states */
  temp_warning =
      temperature_sensor_ok &&
      !temp_alarm &&
      (temperature_c >= (temp_limit_c - TEMP_WARNING_MARGIN_C));

  hum_warning =
      humidity_sensor_ok &&
      !hum_alarm &&
      (humidity_percent >=
       (humidity_limit_percent - HUM_WARNING_MARGIN_PERCENT));

  light_warning =
      light_sensor_ok &&
      !light_alarm &&
      (light_lux <=
       (light_limit_lux + LIGHT_WARNING_MARGIN_LUX));
}

static void ReadSensors(void)
{
  temperature_sensor_ok = (LM75A_GetTemperature(&temperature_c) == HAL_OK);

  if (HumTempSensor_GetValues(&humidity_percent, &hih_temperature_c) == HAL_OK)
  {
    humidity_sensor_ok = true;
  }
  else
  {
    humidity_sensor_ok = false;
  }

  if (light_sensor_ok == false)
  {
    light_sensor_ok = LightSensor_DetectAndInit();
  }

  if (light_sensor_ok == true)
  {
    if (LightSensor_GetLightLevel(&light_lux) != HAL_OK)
    {
      light_sensor_ok = false;
    }
    else if (light_lux < 0.0f)
    {
      light_lux = 0.0f;
    }
  }

  UpdateAlarmStates();
}

static void UpdateLEDs(void)
{
  bool sensor_error =
      (!temperature_sensor_ok ||
       !humidity_sensor_ok ||
       !light_sensor_ok);

  bool all_ok =
      (!sensor_error &&
       !temp_alarm &&
       !hum_alarm &&
       !light_alarm &&
       !temp_warning &&
       !hum_warning &&
       !light_warning);


  /* LED1 - temperature */
  if (temp_alarm)
  {
    HAL_GPIO_WritePin(HMI_LED_1_GPIO_Port,
                      HMI_LED_1_Pin,
                      GPIO_PIN_SET);
  }
  else if (temp_warning)
  {
    HAL_GPIO_WritePin(HMI_LED_1_GPIO_Port,
                      HMI_LED_1_Pin,
                      error_blink_state ?
                      GPIO_PIN_SET : GPIO_PIN_RESET);
  }
  else
  {
    HAL_GPIO_WritePin(HMI_LED_1_GPIO_Port,
                      HMI_LED_1_Pin,
                      GPIO_PIN_RESET);
  }


  /* LED2 - humidity */
  if (hum_alarm)
  {
    HAL_GPIO_WritePin(HMI_LED_2_GPIO_Port,
                      HMI_LED_2_Pin,
                      GPIO_PIN_SET);
  }
  else if (hum_warning)
  {
    HAL_GPIO_WritePin(HMI_LED_2_GPIO_Port,
                      HMI_LED_2_Pin,
                      error_blink_state ?
                      GPIO_PIN_SET : GPIO_PIN_RESET);
  }
  else
  {
    HAL_GPIO_WritePin(HMI_LED_2_GPIO_Port,
                      HMI_LED_2_Pin,
                      GPIO_PIN_RESET);
  }


  /* LED3 - light */
  if (light_alarm)
  {
    HAL_GPIO_WritePin(HMI_LED_3_GPIO_Port,
                      HMI_LED_3_Pin,
                      GPIO_PIN_SET);
  }
  else if (light_warning)
  {
    HAL_GPIO_WritePin(HMI_LED_3_GPIO_Port,
                      HMI_LED_3_Pin,
                      error_blink_state ?
                      GPIO_PIN_SET : GPIO_PIN_RESET);
  }
  else
  {
    HAL_GPIO_WritePin(HMI_LED_3_GPIO_Port,
                      HMI_LED_3_Pin,
                      GPIO_PIN_RESET);
  }


  /* LED4 - system status / sensor error */
  if (sensor_error)
  {
    HAL_GPIO_WritePin(HMI_LED_4_GPIO_Port,
                      HMI_LED_4_Pin,
                      error_blink_state ?
                      GPIO_PIN_SET : GPIO_PIN_RESET);
  }
  else
  {
    HAL_GPIO_WritePin(HMI_LED_4_GPIO_Port,
                      HMI_LED_4_Pin,
                      all_ok ?
                      GPIO_PIN_SET : GPIO_PIN_RESET);
  }
}

static void DrawOverview(void)
{
  char line[24];
  char measured[12];
  char limit[12];

  OLED_Fill(Black);

  OLED_SetCursor(0, 0);
  OLED_WriteString("ENV MONITOR 1/4", Font_7x10, White);

  FormatFloat1(limit, sizeof(limit), temp_limit_c);
  if (temperature_sensor_ok)
  {
    FormatFloat1(measured, sizeof(measured), temperature_c);
    snprintf(line, sizeof(line), "T%s/%sC", measured, limit);
  }
  else
  {
    snprintf(line, sizeof(line), "TERR/%sC", limit);
  }
  OLED_SetCursor(0, 10);
  OLED_WriteString(line, Font_7x10, White);

  FormatFloat1(limit, sizeof(limit), humidity_limit_percent);
  if (humidity_sensor_ok)
  {
    FormatFloat1(measured, sizeof(measured), humidity_percent);
    snprintf(line, sizeof(line), "H%s/%s%%", measured, limit);
  }
  else
  {
    snprintf(line, sizeof(line), "HERR/%s%%", limit);
  }
  OLED_SetCursor(0, 20);
  OLED_WriteString(line, Font_7x10, White);

  if (light_sensor_ok)
  {
    uint32_t actual_lux = (light_lux > 9999.0f) ? 9999U : (uint32_t)(light_lux + 0.5f);
    uint32_t limit_lux = (light_limit_lux > 9999.0f) ? 9999U : (uint32_t)(light_limit_lux + 0.5f);
    snprintf(line, sizeof(line), "L%lu/%lulx", (unsigned long)actual_lux, (unsigned long)limit_lux);
  }
  else
  {
    uint32_t limit_lux = (uint32_t)(light_limit_lux + 0.5f);
    snprintf(line, sizeof(line), "LERR/%lulx", (unsigned long)limit_lux);
  }
  OLED_SetCursor(0, 30);
  OLED_WriteString(line, Font_7x10, White);

  snprintf(line, sizeof(line), "LED T%d H%d L%d",
           temp_alarm ? 1 : 0,
           hum_alarm ? 1 : 0,
           light_alarm ? 1 : 0);
  OLED_SetCursor(0, 40);
  OLED_WriteString(line, Font_7x10, White);

  if (!temperature_sensor_ok || !humidity_sensor_ok || !light_sensor_ok)
  {
    snprintf(line, sizeof(line), "ERR:%s%s%s",
             temperature_sensor_ok ? "" : " T",
             humidity_sensor_ok ? "" : " H",
             light_sensor_ok ? "" : " L");
  }
  else if (temp_alarm || hum_alarm || light_alarm)
  {
    snprintf(line, sizeof(line), "ALARM:%s%s%s",
             temp_alarm ? " T" : "",
             hum_alarm ? " H" : "",
             light_alarm ? " L" : "");
  }
  else
  {
    snprintf(line, sizeof(line), "STATUS: OK");
  }

  OLED_SetCursor(0, 50);
  OLED_WriteString(line, Font_7x10, White);
  OLED_UpdateScreen();
}

static void DrawTemperatureScreen(void)
{
  char line[24];
  char measured[12];
  char limit[12];

  OLED_Fill(Black);

  OLED_SetCursor(0, 0);
  OLED_WriteString("TEMPERATURE 2/4", Font_7x10, White);

  if (temperature_sensor_ok)
  {
    FormatFloat1(measured, sizeof(measured), temperature_c);

    snprintf(line, sizeof(line), "Measured: %s C", measured);
    OLED_SetCursor(0, 15);
    OLED_WriteString(line, Font_7x10, White);
  }
  else
  {
    OLED_SetCursor(0, 15);
    OLED_WriteString("Measured: ERROR", Font_7x10, White);
  }

  FormatFloat1(limit, sizeof(limit), temp_limit_c);

  snprintf(line, sizeof(line), "Limit:    %s C", limit);
  OLED_SetCursor(0, 30);
  OLED_WriteString(line, Font_7x10, White);

  OLED_SetCursor(0, 45);

  if (!temperature_sensor_ok)
  {
    OLED_WriteString("State: SENSOR ERR", Font_7x10, White);
  }
  else if (temp_alarm)
  {
      OLED_WriteString("State: ALARM", Font_7x10, White);
  }
  else if (temp_warning)
  {
      OLED_WriteString("State: WARNING", Font_7x10, White);
  }
  else
  {
      OLED_WriteString("State: OK", Font_7x10, White);
  }

  OLED_UpdateScreen();
}

static void DrawHumidityScreen(void)
{
  char line[24];
  char measured[12];
  char limit[12];

  OLED_Fill(Black);

  OLED_SetCursor(0, 0);
  OLED_WriteString("HUMIDITY 3/4", Font_7x10, White);

  if (humidity_sensor_ok)
  {
    FormatFloat1(measured, sizeof(measured), humidity_percent);

    snprintf(line, sizeof(line), "Measured: %s %%", measured);
    OLED_SetCursor(0, 15);
    OLED_WriteString(line, Font_7x10, White);
  }
  else
  {
    OLED_SetCursor(0, 15);
    OLED_WriteString("Measured: ERROR", Font_7x10, White);
  }

  FormatFloat1(limit, sizeof(limit), humidity_limit_percent);

  snprintf(line, sizeof(line), "Limit:    %s %%", limit);
  OLED_SetCursor(0, 30);
  OLED_WriteString(line, Font_7x10, White);

  OLED_SetCursor(0, 45);

  if (!humidity_sensor_ok)
  {
    OLED_WriteString("Sensor not present", Font_7x10, White);
  }
  else if (hum_alarm)
  {
    OLED_WriteString("State: ALARM", Font_7x10, White);
  }
  else
  {
    OLED_WriteString("State: OK", Font_7x10, White);
  }

  OLED_UpdateScreen();
}

static void DrawDisplay(void)
{
  switch (current_screen)
  {
    case SCREEN_OVERVIEW:
      DrawOverview();
      break;

    case SCREEN_TEMPERATURE:
      DrawTemperatureScreen();
      break;

    case SCREEN_HUMIDITY:
      DrawHumidityScreen();
      break;

    case SCREEN_LIGHT:
      DrawLightScreen();
      break;

    default:
      current_screen = SCREEN_OVERVIEW;
      DrawOverview();
      break;
  }
}

static void HandleDisplayButtons(void)
{
  uint32_t now = HAL_GetTick();

  bool left =
      (HAL_GPIO_ReadPin(ENC_PHASE_B_GPIO_Port,
                        ENC_PHASE_B_Pin) == GPIO_PIN_SET);

  bool right =
      (HAL_GPIO_ReadPin(ENC_PHASE_A_GPIO_Port,
                        ENC_PHASE_A_Pin) == GPIO_PIN_SET);

  bool middle =
      (HAL_GPIO_ReadPin(HMI_BTN_3_GPIO_Port,
                        HMI_BTN_3_Pin) == GPIO_PIN_SET);


  bool left_pressed =
      left && !button_left_prev;

  bool right_pressed =
      right && !button_right_prev;

  bool middle_pressed =
      middle && !button_middle_prev;


  button_left_prev = left;
  button_right_prev = right;
  button_middle_prev = middle;


  if ((now - button_last_time) < BUTTON_DEBOUNCE_MS)
  {
    return;
  }


  /* Middle button -> return to main screen */
  if (middle_pressed)
  {
    current_screen = SCREEN_OVERVIEW;
    button_last_time = now;

    DrawDisplay();
    display_time = now;
  }

  /* Right button -> next screen */
  else if (right_pressed)
  {
    current_screen++;

    if (current_screen >= SCREEN_COUNT)
    {
      current_screen = SCREEN_OVERVIEW;
    }

    button_last_time = now;

    DrawDisplay();
    display_time = now;
  }

  /* Left button -> previous screen */
  else if (left_pressed)
  {
    if (current_screen == SCREEN_OVERVIEW)
    {
      current_screen = SCREEN_COUNT - 1;
    }
    else
    {
      current_screen--;
    }

    button_last_time = now;

    DrawDisplay();
    display_time = now;
  }
}

static void DrawLightScreen(void)
{
  char line[24];

  OLED_Fill(Black);

  OLED_SetCursor(0, 0);
  OLED_WriteString("LIGHT 4/4", Font_7x10, White);

  if (light_sensor_ok)
  {
    uint32_t actual_lux =
        (light_lux > 9999.0f) ?
        9999U :
        (uint32_t)(light_lux + 0.5f);

    snprintf(line,
             sizeof(line),
             "Measured: %lu lx",
             (unsigned long)actual_lux);

    OLED_SetCursor(0, 15);
    OLED_WriteString(line, Font_7x10, White);
  }
  else
  {
    OLED_SetCursor(0, 15);
    OLED_WriteString("Measured: ERROR", Font_7x10, White);
  }

  uint32_t limit_lux =
      (light_limit_lux > 9999.0f) ?
      9999U :
      (uint32_t)(light_limit_lux + 0.5f);

  snprintf(line,
           sizeof(line),
           "Minimum:  %lu lx",
           (unsigned long)limit_lux);

  OLED_SetCursor(0, 30);
  OLED_WriteString(line, Font_7x10, White);

  OLED_SetCursor(0, 45);

  if (!light_sensor_ok)
  {
    OLED_WriteString("State: SENSOR ERR", Font_7x10, White);
  }
  else if (light_alarm)
  {
    OLED_WriteString("State: ALARM", Font_7x10, White);
  }
  else if (light_warning)
  {
    OLED_WriteString("State: WARNING", Font_7x10, White);
  }
  else
  {
    OLED_WriteString("State: OK", Font_7x10, White);
  }

  OLED_UpdateScreen();
}

void EnvMonitor_Init(void)
{
  uint16_t raw_temp = 0;
  uint16_t raw_hum = 0;
  uint16_t raw_light = 0;

  temperature_c = 0.0f;
  humidity_percent = 0.0f;
  hih_temperature_c = 0.0f;
  light_lux = 0.0f;

  temperature_sensor_ok = false;
  humidity_sensor_ok = false;
  light_sensor_ok = false;

  temp_alarm = false;
  hum_alarm = false;
  light_alarm = false;

  temp_warning = false;
  hum_warning = false;
  light_warning = false;

  error_blink_state = false;

  current_screen = SCREEN_OVERVIEW;

  button_left_prev =
      (HAL_GPIO_ReadPin(ENC_PHASE_B_GPIO_Port,
                        ENC_PHASE_B_Pin) == GPIO_PIN_SET);

  button_right_prev =
      (HAL_GPIO_ReadPin(ENC_PHASE_A_GPIO_Port,
                        ENC_PHASE_A_Pin) == GPIO_PIN_SET);

  button_middle_prev =
      (HAL_GPIO_ReadPin(HMI_BTN_3_GPIO_Port,
                        HMI_BTN_3_Pin) == GPIO_PIN_SET);

  button_last_time = HAL_GetTick();

  if (ReadPotentiometers(&raw_temp, &raw_hum, &raw_light) == HAL_OK)
  {
    pot_temp_raw = MovingAverage_Update(&pot_temp_avg, raw_temp);
    pot_hum_raw = MovingAverage_Update(&pot_hum_avg, raw_hum);
    pot_light_raw = MovingAverage_Update(&pot_light_avg, raw_light);
  }

  temp_limit_c = MapFloat(pot_temp_raw, TEMP_LIMIT_MIN_C, TEMP_LIMIT_MAX_C);
  humidity_limit_percent = MapFloat(pot_hum_raw, HUM_LIMIT_MIN_PERCENT, HUM_LIMIT_MAX_PERCENT);
  light_limit_lux = MapFloat(pot_light_raw, 0.0f, LIGHT_LIMIT_MAX_LUX);

  light_sensor_ok = LightSensor_DetectAndInit();
  ReadSensors();
  UpdateLEDs();
  DrawDisplay();

  adc_time = HAL_GetTick();
  sensor_time = HAL_GetTick();
  display_time = HAL_GetTick();
  error_blink_time = HAL_GetTick();
}

void EnvMonitor_Task(void)
{
  uint32_t now = HAL_GetTick();

  HandleDisplayButtons();

  if ((now - adc_time) >= ADC_UPDATE_MS)
  {
    uint16_t raw_temp;
    uint16_t raw_hum;
    uint16_t raw_light;
    adc_time = now;

    if (ReadPotentiometers(&raw_temp, &raw_hum, &raw_light) == HAL_OK)
    {
      pot_temp_raw = MovingAverage_Update(&pot_temp_avg, raw_temp);
      pot_hum_raw = MovingAverage_Update(&pot_hum_avg, raw_hum);
      pot_light_raw = MovingAverage_Update(&pot_light_avg, raw_light);

      temp_limit_c = MapFloat(pot_temp_raw, TEMP_LIMIT_MIN_C, TEMP_LIMIT_MAX_C);
      humidity_limit_percent = MapFloat(pot_hum_raw, HUM_LIMIT_MIN_PERCENT, HUM_LIMIT_MAX_PERCENT);
      light_limit_lux = MapFloat(pot_light_raw, 0.0f, LIGHT_LIMIT_MAX_LUX);

      UpdateAlarmStates();
    }
  }

  if ((now - sensor_time) >= SENSOR_UPDATE_MS)
  {
    sensor_time = now;
    ReadSensors();
  }

  if ((now - error_blink_time) >= ERROR_BLINK_MS)
  {
    error_blink_time = now;
    error_blink_state = !error_blink_state;
  }

  UpdateLEDs();

  if ((now - display_time) >= DISPLAY_UPDATE_MS)
  {
    display_time = now;
    DrawDisplay();
  }
}
