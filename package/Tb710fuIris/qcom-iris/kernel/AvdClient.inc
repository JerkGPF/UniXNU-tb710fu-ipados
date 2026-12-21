// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <kern/task_ref.h>

OSDefineMetaClassAndStructors(Tb710fuIrisAVDClient, IOUserClient)

bool Tb710fuIrisAVDClient::initWithTask(task_t task, void *token, UInt32 type, OSDictionary *properties) {
    // No task identity, device type or stream policy from user properties.
    if (!task || task == kernel_task || task != current_task() ||
        !IOUserClient::initWithTask(task, token, type, properties)) return false;
    lifetime = IOLockAlloc();
    if (!lifetime) return false;
    task_reference(task);
    owner = task;
    return true;
}

bool Tb710fuIrisAVDClient::start(IOService *provider) {
    const auto *device = OSDynamicCast(Tb710fuIrisAVD, provider);
    if (!lifetime || !device || !iris_avd_available() || !IOUserClient::start(provider)) return false;
    IOLockLock(lifetime);
    const bool ok = !closing && !connection &&
                    (connection = avd26::connectStream(owner, device->parser())) != nullptr;
    IOLockUnlock(lifetime);
    if (!ok) IOUserClient::stop(provider);
    return ok;
}

IOReturn Tb710fuIrisAVDClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                                            IOExternalMethodDispatch *, OSObject *, void *) {
    if (!lifetime || !args || args->selector != selector) return kIOReturnBadArgument;
    IOLockLock(lifetime);
    IOReturn result = kIOReturnNotReady;
    if (!closing && connection) result = avd26::dispatch(connection, *args);
    IOLockUnlock(lifetime);
    return result;
}

void Tb710fuIrisAVDClient::shutdownConnection() {
    if (!lifetime) return;
    IOLockLock(lifetime);
    closing = true;
    auto *c = connection;
    connection = nullptr;
    IOLockUnlock(lifetime);
    avd26::disconnectStream(c);
}

IOReturn Tb710fuIrisAVDClient::clientClose() {
    shutdownConnection();
    if (!isInactive()) terminate();
    return kIOReturnSuccess;
}

void Tb710fuIrisAVDClient::free() {
    shutdownConnection();
    if (owner) task_deallocate(owner);
    if (lifetime) IOLockFree(lifetime);
    IOUserClient::free();
}
