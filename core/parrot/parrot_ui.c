// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The parrot screen's service calls (ui_svc.h) onto the parrot (parrot.h); they replace the weak stand-ins
#include "config.h"
#include "../ui/ui_svc.h"
#include "parrot/parrot.h"

void ui_svc_parrot_enable(bool on) { parrot_enable(on); }
bool ui_svc_parrot_replay(void) { return parrot_replay(); }

bool ui_svc_parrot_status(parrot_status_t *st)
{
	parrot_get_status(st);
	return true;
}
