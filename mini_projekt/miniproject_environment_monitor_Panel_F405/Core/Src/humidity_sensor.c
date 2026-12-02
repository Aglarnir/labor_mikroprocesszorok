/*
 * humidity_sensor.c
 */

#include "main.h"
#include "i2c.h"
#include "humidity_sensor.h"

HAL_StatusTypeDef HumTempSensor_GetValues(float* humidity, float* temperature)
{
  uint8_t receive_buffer[4] = {0};
  uint16_t humidity_reg;
  uint16_t temperature_reg;

  /* Measurement Request: address-only write, as in the original laboratory driver. */
  if (HAL_I2C_Master_Transmit(&hi2c1, TempHum_Sensor_ADDRESS, NULL, 0,
                              TempHum_Sensor_TIMEOUT) != HAL_OK)
  {
    return HAL_ERROR;
  }

  HAL_Delay(TempHum_Sensor_MEASURE_DELAY);

  if (HAL_I2C_Master_Receive(&hi2c1, TempHum_Sensor_ADDRESS, receive_buffer, 4,
                             TempHum_Sensor_TIMEOUT) != HAL_OK)
  {
    return HAL_ERROR;
  }

  /* S1:S0 must be 00 for fresh valid data. */
  if ((receive_buffer[0] & 0xC0U) != 0U)
  {
    return HAL_ERROR;
  }

  receive_buffer[0] &= 0x3FU;
  humidity_reg = ((uint16_t)receive_buffer[0] << 8) | receive_buffer[1];
  temperature_reg = (((uint16_t)receive_buffer[2] << 8) | receive_buffer[3]) >> 2;

  if (humidity != NULL)
  {
    *humidity = ((float)humidity_reg / 16382.0f) * 100.0f;
  }

  if (temperature != NULL)
  {
    *temperature = (((float)temperature_reg / 16382.0f) * 165.0f) - 40.0f;
  }

  return HAL_OK;
}

HAL_StatusTypeDef HumTempSensor_GetTemperature(float* temperature)
{
  return HumTempSensor_GetValues(NULL, temperature);
}

HAL_StatusTypeDef HumTempSensor_GetHumidity(float* humidity)
{
  return HumTempSensor_GetValues(humidity, NULL);
}

HAL_StatusTypeDef HumTempSensor_GetStatus(uint8_t* status)
{
  uint8_t receive_buffer[4] = {0};

  if (status == NULL)
  {
    return HAL_ERROR;
  }

  if (HAL_I2C_Master_Transmit(&hi2c1, TempHum_Sensor_ADDRESS, NULL, 0,
                              TempHum_Sensor_TIMEOUT) != HAL_OK)
  {
    return HAL_ERROR;
  }

  HAL_Delay(TempHum_Sensor_MEASURE_DELAY);

  if (HAL_I2C_Master_Receive(&hi2c1, TempHum_Sensor_ADDRESS, receive_buffer, 4,
                             TempHum_Sensor_TIMEOUT) != HAL_OK)
  {
    return HAL_ERROR;
  }

  *status = receive_buffer[0] & 0xC0U;
  return HAL_OK;
}
