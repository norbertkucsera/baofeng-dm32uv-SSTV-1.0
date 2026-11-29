// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The SSTV service's lock in the firmware (sstv_svc.h): the scheduler held for the short copies between the UI and
// radio tasks (a status, a 640-byte row), as the DMR data service does; interrupts keep running
#include "FreeRTOS.h"
#include "task.h"
#include "sstv/sstv_svc.h"

void sstv_lock(void)
{
	vTaskSuspendAll();
}

void sstv_unlock(void)
{
	(void)xTaskResumeAll();
}
