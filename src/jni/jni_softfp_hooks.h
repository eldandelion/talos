#ifndef SHADOWGUN_JNI_SOFTFP_HOOKS_H
#define SHADOWGUN_JNI_SOFTFP_HOOKS_H

#include <jni.h>

/* Install ARM softfp <-> hardfp JNI Call*Float/Double* and *Float/DoubleField
 * wrappers onto iface while saving the original hardfp JNINativeInterface once. */
void jni_install_softfp_hooks(JNINativeInterface &iface);

/* Returns the captured hardfp JNINativeInterface for host-internal C++ calls. */
const JNINativeInterface *jni_get_orig_hardfp_interface(void);

#endif /* SHADOWGUN_JNI_SOFTFP_HOOKS_H */
