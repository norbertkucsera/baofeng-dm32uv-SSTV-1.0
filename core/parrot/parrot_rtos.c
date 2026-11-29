// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The parrot's lock in the firmware (parrot.h): the scheduler held for the short status copies between the UI and
// radio tasks; interrupts keep running
#include "FreeRTOS.h"
#include "task.h"
#include "parrot/parrot.h"

void parrot_lock(void)
{
	vTaskSuspendAll();
}

void parrot_unlock(void)
{
	(void)xTaskResumeAll();
}
