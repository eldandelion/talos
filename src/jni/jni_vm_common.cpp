#include "jni/jni_vm_common.hpp"

#include <utility>

std::unique_ptr<jnivm::VM> jni_vm_create(JniVmHook hook) {
    std::unique_ptr<jnivm::VM> vm = std::make_unique<jnivm::VM>(true /* skipInit */, false /* ReturnNull */);
    vm->AddHook(std::move(hook));
    vm->initialize();
    return vm;
}

void jni_vm_destroy(std::unique_ptr<jnivm::VM> &vm) {
    vm.reset();
}
