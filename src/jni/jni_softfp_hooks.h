#ifndef TALOS_JNI_SOFTFP_HOOKS_H
#define TALOS_JNI_SOFTFP_HOOKS_H

#include <jni.h>

/* Install ARM softfp <-> hardfp JNI Call*Float/Double* and *Float/DoubleField
 * wrappers onto iface while saving the original hardfp JNINativeInterface once. */
void jni_install_softfp_hooks(JNINativeInterface &iface);

#endif /* TALOS_JNI_SOFTFP_HOOKS_H */
