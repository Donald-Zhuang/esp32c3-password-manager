#pragma once
#include <stdint.h>
typedef int BaseType_t;
#define pdTRUE 1
#define pdFALSE 0
#define portMAX_DELAY 0xFFFFFFFFu
typedef struct { int locked; } portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED { 0 }
#define portENTER_CRITICAL(p) do { (p)->locked = 1; } while (0)
#define portEXIT_CRITICAL(p) do { (p)->locked = 0; } while (0)
typedef struct { int locked; } StaticSemaphore_t;
typedef StaticSemaphore_t *SemaphoreHandle_t;
