// SPDX-License-Identifier: BSD-2-Clause-Patent
// The Mach scheduler interfaces are private to the osfmk build context.
#include <kern/thread.h>
#include <kern/sched.h>

kern_return_t iris_start_copy_thread(thread_continue_t, void *, thread_t *);

kern_return_t
iris_start_copy_thread(thread_continue_t entry, void *argument, thread_t *thread)
{
    return kernel_thread_start_priority(entry, argument, BASEPRI_USER_INITIATED, thread);
}
