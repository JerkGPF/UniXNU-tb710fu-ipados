// SPDX-License-Identifier: BSD-2-Clause-Patent
// Import an IOSurface already held by the caller through its own Mach
// send right. The port name belongs to the calling task, even on error.
static IOReturn importSurface(IOUserClient *client, IOUserClient *holder, uint32_t id,
                              uint8_t *result, bool &exported) {
    exported = false;
    const uint64_t create[2] = {id, 0};
    uint64_t port = 0;
    auto status = surfaceMethod(holder, SurfaceCreatePort, create, 2, &port, 1, nullptr, 0);
    if (status) return status;
    if (!port || port >= UINT32_MAX) return kIOReturnBadArgument;
    exported = true;
    status = surfaceMethod(client, SurfaceLookupFromPort, &port, 1, nullptr, 0, result, LockResultBytes);
    mach_port_deallocate(get_task_ipcspace(current_task()), mach_port_name_t(port));
    return status;
}
