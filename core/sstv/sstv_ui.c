// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The SSTV screen's service calls (ui_svc.h) onto the SSTV service (sstv_svc.h); they replace the weak stand-ins
#include "config.h"
#include "../ui/ui_svc.h"
#include "sstv/sstv_svc.h"

void ui_svc_sstv_listen(bool on) { sstv_listen(on); }
bool ui_svc_sstv_send(uint8_t src) { return sstv_send(src); }
void ui_svc_sstv_cancel(void) { sstv_send_cancel(); }
void ui_svc_sstv_set_mode(uint8_t mode) { sstv_set_tx_mode(mode); }
bool ui_svc_sstv_save(void) { return sstv_save(); }
void ui_svc_sstv_reset(void) { sstv_rx_reset(); }
bool ui_svc_sstv_delete(uint8_t slot) { return sstv_delete(slot); }

bool ui_svc_sstv_status(sstv_status_t *s)
{
	sstv_get_status(s);
	return true;
}

bool ui_svc_sstv_row(uint16_t *row, uint16_t *rgb565) { return sstv_row_take(row, rgb565); }
bool ui_svc_sstv_screen_row(uint16_t row, uint16_t *rgb565) { return sstv_screen_row(row, rgb565); }
bool ui_svc_sstv_slot_row(uint8_t slot, uint16_t row, uint16_t *rgb565) { return sstv_slot_row(slot, row, rgb565); }
