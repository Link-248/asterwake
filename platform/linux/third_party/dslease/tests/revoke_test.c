// SPDX-License-Identifier: MIT
/* A lease that ends while the panel waits for a flip: the lease keeps its fd (the panel still uses it), and the
 * panel's waits end instead of repeating on an fd that is hung up or closed. An alarm ends a wait that spins. */
#include "platform/linux/third_party/dslease/src/dsl_kms.c"
#include "platform/linux/third_party/dslease/src/dsl_lease.c"

#include <assert.h>
#include <fcntl.h>
#include <signal.h>

static struct dsl_panel *panel_with_flip_pending(int fd)
{
	struct dsl_panel *panel = calloc(1, sizeof(*panel));
	assert(panel);
	panel->fd = fd;
	panel->flip_pending = true;
	return panel;
}

int main(void)
{
	alarm(10);

	/* the compositor ends the lease: the fd stays open and the lease's, the lease reads as ended */
	int ends[2];
	assert(pipe(ends) == 0);
	struct dsl_lease lease = {.leased_fd = ends[0]};
	lease_finished(&lease, NULL);
	assert(lease.finished);
	assert(lease.leased_fd == ends[0] && fcntl(ends[0], F_GETFD) != -1);

	/* the far end is gone (POLLHUP), a flip is pending: no event will come */
	close(ends[1]);
	struct dsl_panel *panel = panel_with_flip_pending(ends[0]);
	assert(dsl_panel_handle_events(panel) == -ENODEV);
	dsl_panel_close(panel);

	/* the same with an fd that is not open at all (POLLNVAL) */
	close(ends[0]);
	panel = panel_with_flip_pending(ends[0]);
	assert(dsl_panel_handle_events(panel) == -ENODEV);
	dsl_panel_close(panel);

	/* an open fd with nothing to read: no event waits, the flip stays pending and close gives up after its wait */
	assert(pipe(ends) == 0);
	panel = panel_with_flip_pending(ends[0]);
	assert(dsl_panel_handle_events(panel) == 0 && panel->flip_pending);
	dsl_panel_close(panel);

	puts("revoke_test: ok");
	return 0;
}
