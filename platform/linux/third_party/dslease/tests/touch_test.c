// SPDX-License-Identifier: MIT
/* dsl_touch_read against input reports written to a pipe: a press and a release that arrive in one read are two
 * changes, in order, with the press at the position its report gave. */
#include "platform/linux/third_party/dslease/src/dsl_touch.c"

#include <assert.h>

static void put(int fd, uint16_t type, uint16_t code, int32_t value)
{
	struct input_event event = {.type = type, .code = code, .value = value};
	assert(write(fd, &event, sizeof(event)) == (ssize_t)sizeof(event));
}

static void tap(int fd, int x, int y)
{
	put(fd, EV_ABS, ABS_MT_SLOT, 0);
	put(fd, EV_ABS, ABS_MT_TRACKING_ID, 7);
	put(fd, EV_ABS, ABS_MT_POSITION_X, x);
	put(fd, EV_ABS, ABS_MT_POSITION_Y, y);
	put(fd, EV_SYN, SYN_REPORT, 0);
	put(fd, EV_ABS, ABS_MT_TRACKING_ID, -1);
	put(fd, EV_SYN, SYN_REPORT, 0);
}

int main(void)
{
	int ends[2];
	assert(pipe2(ends, O_NONBLOCK) == 0);
	struct dsl_touch touch = {.fd = ends[0], .multi_slot = true, .range_x = 1000, .range_y = 2000};
	struct dsl_touch_point point;

	assert(!dsl_touch_read(&touch, &point));
	assert(!point.down);

	/* a quick tap: both reports are in the pipe before the first read */
	tap(ends[1], 250, 500);
	assert(dsl_touch_read(&touch, &point));
	assert(point.down && point.x == 0.25f && point.y == 0.25f);
	assert(dsl_touch_read(&touch, &point));
	assert(!point.down);
	assert(!dsl_touch_read(&touch, &point));
	assert(!point.down);

	/* two taps in one read: four changes, none merged */
	tap(ends[1], 100, 200);
	tap(ends[1], 900, 1800);
	bool want_down[] = {true, false, true, false};
	float want_x[] = {0.1f, 0.1f, 0.9f, 0.9f};
	for (int i = 0; i < 4; i++) {
		assert(dsl_touch_read(&touch, &point));
		assert(point.down == want_down[i]);
		if (point.down)
			assert(point.x == want_x[i]);
	}
	assert(!dsl_touch_read(&touch, &point));

	/* a held finger that does not move reports nothing new */
	put(ends[1], EV_ABS, ABS_MT_TRACKING_ID, 8);
	put(ends[1], EV_SYN, SYN_REPORT, 0);
	put(ends[1], EV_SYN, SYN_REPORT, 0);
	assert(dsl_touch_read(&touch, &point) && point.down);
	assert(!dsl_touch_read(&touch, &point) && point.down);

	puts("touch_test: ok");
	return 0;
}
