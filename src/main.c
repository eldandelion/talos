#include "loader/talos_app.h"
#include <stddef.h>

int main(int argc, char **argv) {
    return talos_run_cli(argc, argv, NULL);
}
