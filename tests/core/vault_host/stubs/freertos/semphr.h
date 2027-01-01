#pragma once
#include "FreeRTOS.h"
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *buf);
BaseType_t xSemaphoreTake(SemaphoreHandle_t m, uint32_t ticks);
BaseType_t xSemaphoreGive(SemaphoreHandle_t m);
