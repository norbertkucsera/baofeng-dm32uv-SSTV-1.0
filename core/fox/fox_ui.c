// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The fox hunt screen's service calls (ui_svc.h) onto the fox hunt (fox.h); they replace the weak stand-ins
#include "config.h"
#include "../ui/ui_svc.h"
#include "fox/fox.h"

void ui_svc_fox_enable(bool on) { fox_enable(on); }
void ui_svc_fox_tone(bool on) { fox_set_tone(on); }
void ui_svc_fox_clear(void) { fox_clear(); }

bool ui_svc_fox_get(fox_view_t *v)
{
	fox_get(v);
	return true;
}
