// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The fox hunt's lock in the firmware (fox.h): the scheduler held for the short copies between the UI and radio tasks
// (a reading, a 240-byte history); interrupts keep running
#include "FreeRTOS.h"
#include "task.h"
#include "fox/fox.h"

void fox_lock(void)
{
	vTaskSuspendAll();
}

void fox_unlock(void)
{
	(void)xTaskResumeAll();
}
