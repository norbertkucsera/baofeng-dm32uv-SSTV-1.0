// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// APRS message store and forward (core/aprs/aprs_relay.c, docs/spec/aprs.md 9.2): a message whose ack comes in time is
// let go; one whose ack doesn't is kept, the sender told, handed to the addressee as a third-party packet when it is
// heard, tried three times, and its ack carried back the same way; bulletins, unnumbered messages and our own are left
// alone; a full table gives up the oldest; a day later a kept message goes.
#include <stdio.h>
#include <string.h>
#include "aprs/aprs_relay.h"
#include "aprs/aprs_fmt.h"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define ME	"YO5RLY-7"

static aprs_relay_t r;
static const char *recent;	// the station the engine's list has heard lately (NULL: none)

static bool heard(const char *call, uint32_t secs, void *ctx)
{
	(void)ctx;
	(void)secs;
	return recent != NULL && strcmp(call, recent) == 0;
}

// What src sent, as heard: an information field through the parser
static void hear(const char *src, const char *info, uint32_t now)
{
	aprs_parsed_t p;
	ax25_addr_t dst;
	memset(&dst, 0, sizeof(dst));
	memcpy(dst.call, "APRS", 4);
	aprs_parse(&dst, (const uint8_t *)info, strlen(info), &p);
	aprs_relay_heard(&r, src, now);
	if (p.type == APRS_T_MESSAGE)
		aprs_relay_message(&r, ME, src, &p, now);
}

static int drain(uint32_t now, aprs_relay_out_t *last)
{
	int n = 0;
	aprs_relay_out_t o;
	while (aprs_relay_next(&r, ME, now, heard, NULL, &o)) {
		*last = o;
		n++;
	}
	return n;
}

int main(void)
{
	aprs_relay_out_t o;
	char info[300];
	aprs_relay_init(&r);

	// An ack in time: nothing kept
	hear("YO5AAA", ":YO5BBB   :hello{1", 0);
	hear("YO5BBB", ":YO5AAA   :ack1", 20000);
	CHECK(drain(400000, &o) == 0 && aprs_relay_count(&r) == 0, "acked in time: let go");

	// No ack in 3 min: kept, the sender told
	hear("YO5AAA", ":YO5BBB   :are you there?{2", 1000000);
	hear("YO5AAA", ":YO5BBB   :are you there?{2", 1030000);	// the sender's retries
	CHECK(drain(1000000 + APRS_RELAY_WATCH_MS - 1000, &o) == 0, "not yet");
	CHECK(drain(1000000 + APRS_RELAY_WATCH_MS, &o) == 1 && o.kind == APRS_RELAY_OUT_NOTIFY, "the sender told");
	CHECK(strcmp(o.to, "YO5AAA") == 0 && strcmp(o.text, "YO5BBB not reached, kept by " ME) == 0, "notice: %s %s",
	      o.to, o.text);
	CHECK(aprs_relay_count(&r) == 1 && r.kept == 1, "one kept");
	CHECK(drain(1500000, &o) == 0, "nothing more while the addressee isn't heard");

	// The addressee heard: handed over after the settle, three tries 30 s apart, then wait again
	uint32_t t = 2000000;
	hear("YO5BBB", "!4703.00N/02155.00E-hiking", t);
	CHECK(drain(t + 1000, &o) == 0, "settling");
	CHECK(drain(t + APRS_RELAY_SETTLE_MS, &o) == 1 && o.kind == APRS_RELAY_OUT_DELIVER, "handed over");
	CHECK(strcmp(o.src, "YO5AAA") == 0 && strcmp(o.to, "YO5BBB") == 0 && strcmp(o.msgno, "2") == 0 &&
	      strcmp(o.text, "are you there?") == 0 && !o.is_ack, "the message as it was");
	size_t n = aprs_relay_info(&o, ME, "APRDF0", info, sizeof(info));
	CHECK(n > 0 && strcmp(info, "}YO5AAA>APRDF0," ME "*::YO5BBB   :are you there?{2") == 0, "third party: %s", info);
	CHECK(drain(t + APRS_RELAY_SETTLE_MS + APRS_RELAY_RETRY_MS, &o) == 1, "second try");
	CHECK(drain(t + APRS_RELAY_SETTLE_MS + 2 * APRS_RELAY_RETRY_MS, &o) == 1, "third try");
	CHECK(drain(t + APRS_RELAY_SETTLE_MS + 3 * APRS_RELAY_RETRY_MS, &o) == 0, "then waits");
	CHECK(aprs_relay_count(&r) == 1, "still kept");

	// Heard again: handed over, and this time acked; the ack goes back to the sender when it is heard
	t = 3000000;
	hear("YO5BBB", ">back on the trail", t);
	CHECK(drain(t + APRS_RELAY_SETTLE_MS, &o) == 1 && o.kind == APRS_RELAY_OUT_DELIVER, "handed over again");
	hear("YO5BBB", ":YO5AAA   :ack2", t + 10000);
	CHECK(r.delivered == 1 && aprs_relay_count(&r) == 1, "delivered; the ack kept for the sender");
	CHECK(drain(t + 20000, &o) == 0, "the sender not heard yet");
	hear("YO5AAA", ">at camp", t + 60000);
	CHECK(drain(t + 60000 + APRS_RELAY_SETTLE_MS, &o) == 1 && o.is_ack && strcmp(o.to, "YO5AAA") == 0 &&
	      strcmp(o.src, "YO5BBB") == 0, "the ack handed to the sender");
	n = aprs_relay_info(&o, ME, "APRDF0", info, sizeof(info));
	CHECK(n > 0 && strcmp(info, "}YO5BBB>APRDF0," ME "*::YO5AAA   :ack2") == 0, "ack third party: %s", info);
	CHECK(drain(t + 60000 + APRS_RELAY_SETTLE_MS + APRS_RELAY_RETRY_MS, &o) == 1, "the ack's second try");
	CHECK(drain(t + 60000 + APRS_RELAY_SETTLE_MS + 2 * APRS_RELAY_RETRY_MS, &o) == 0 && aprs_relay_count(&r) == 0,
	      "the ack is dropped after two");

	// The addressee heard lately when the watch ends: handed over at once with the notice
	recent = "YO5DDD";
	t = 4000000;
	hear("YO5CCC", ":YO5DDD   :meet at 5{7", t);
	int k = drain(t + APRS_RELAY_WATCH_MS, &o);
	CHECK(k == 2 && o.kind == APRS_RELAY_OUT_DELIVER, "notice and hand-over at once: %d", k);
	recent = NULL;
	hear("YO5DDD", ":YO5CCC   :ack7", t + APRS_RELAY_WATCH_MS + 5000);
	aprs_relay_init(&r);

	// Left alone: no number, bulletins, ours
	hear("YO5AAA", ":YO5BBB   :no number", 0);
	hear("YO5AAA", ":BLN1     :club meeting{3", 0);
	hear("YO5AAA", ":" ME " :to the relay{4", 0);
	hear(ME, ":YO5BBB   :from us{5", 0);
	CHECK(drain(APRS_RELAY_WATCH_MS, &o) == 0 && aprs_relay_count(&r) == 0, "left alone");

	// A full table gives up the oldest kept
	for (unsigned i = 0; i < APRS_RELAY_SLOTS + 2; i++) {
		char m[40];
		snprintf(m, sizeof(m), ":YO5ZZ%c   :m{%u", 'A' + i, i + 10);
		hear("YO5AAA", m, i * 1000u);
	}
	drain(APRS_RELAY_WATCH_MS + 20000, &o);
	CHECK(aprs_relay_count(&r) == APRS_RELAY_SLOTS, "the table holds %u", aprs_relay_count(&r));

	// A day later it goes
	drain(APRS_RELAY_KEEP_MS + 20000, &o);
	CHECK(aprs_relay_count(&r) == 0 && r.dropped == APRS_RELAY_SLOTS, "a day later: %u kept, %u dropped",
	      aprs_relay_count(&r), r.dropped);

	if (failures) {
		printf("aprsRelayTest: %d failures\n", failures);
		return 1;
	}
	printf("aprsRelayTest: all passed\n");
	return 0;
}
