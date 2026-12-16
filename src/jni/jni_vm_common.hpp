#ifndef TALOS_JNI_VM_COMMON_HPP
#define TALOS_JNI_VM_COMMON_HPP

#include <jnivm.h>
#include <functional>
#include <memory>

/* Shared construction/destruction path for the embedded libjnivm VMs used by
 * the M1 and M2 JNI bridges. M1 and M2 each own a separate VM instance; only
 * the lifecycle mechanics live here. */
using JniVmHook = std::function<void(JNINativeInterface &)>;

std::unique_ptr<jnivm::VM> jni_vm_create(JniVmHook hook);
void jni_vm_destroy(std::unique_ptr<jnivm::VM> &vm);

#endif /* TALOS_JNI_VM_COMMON_HPP */
