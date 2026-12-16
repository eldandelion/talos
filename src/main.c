#include "loader/m2_runtime.h"
#include "loader/talos_app.h"

#include <stddef.h>
#include <stdio.h>
#include <unistd.h>

int main(int argc, char **argv) {
    int rc = talos_run_cli(argc, argv, NULL);
    if (!talos_native_activity_did_exit()) {
        /*
         * The guest android_main thread did not exit within the APP_CMD_DESTROY
         * grace period (native_activity_m2.cpp). talos_run_cli() has already
         * performed its LIFO shutdown; terminate at the process boundary with
         * _exit() so C++ static destructors/atexit handlers cannot hang on the
         * still-running guest thread.
         */
        fflush(stdout);
        fflush(stderr);
        _exit(rc);
    }
    return rc;
}
