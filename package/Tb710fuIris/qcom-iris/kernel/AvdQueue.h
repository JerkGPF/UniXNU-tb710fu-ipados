// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#ifdef KERNEL
#include <IOKit/IOUserClient.h>
#endif
#include "AvdReplay.h"
#include "AvdCreate.h"

namespace avd26 {
// Internal kernel API, called by the per-connection dispatcher.
// One serialized owner calls pump on the decoder worker, never in the
// device sink. Stop and join that worker before closing the queue.
struct Queue;
enum class Step { Idle, Progress, Delivered, Drained, Failed };

// Receiver registration precedes Create. A failed open leaves the
// reference here for retry or teardown. A successful open transfers it.
class Receiver {
    OSAsyncReference64 ref = {};
    friend Queue *openQueue(Receiver &, const Configuration &, uint32_t, Codec);
public:
    Receiver() = default;
    Receiver(const Receiver &) = delete;
    Receiver &operator=(const Receiver &) = delete;
    ~Receiver();
    void reset();
    IOReturn attach(IOExternalMethodArguments &args);
};
Queue *openQueue(Receiver &receiver, const Configuration &config, uint32_t visibleHeight, Codec codec);
// Profile must come from an independently validated backend, not from
// user input. Failure requires closing this queue and discarding output.
bool prepareReply(Queue *q, task_t owner, Bytes request, const UserParserProfile &profile,
                  uint8_t *out, unsigned size);
Step pump(Queue *q);
bool drain(Queue *q);
void closeQueue(Queue *q);
}
