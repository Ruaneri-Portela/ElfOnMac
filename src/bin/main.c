#include "elfonmac.h"
#include <stdio.h>
#include <string.h>
#ifdef EOM_ENABLE_HVF
#include "src/lib/engine/hvf/arm64/runtime.h"
#endif

int main(int argc, const char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--backend=hvf")) {
#ifdef EOM_ENABLE_HVF
        return eom_hvf_run(argc - 2, argv + 2);
#else
        fprintf(stderr, "hvf: backend not built for this architecture\n");
        return 2;
#endif
    }
    if (argc > 1 && !strcmp(argv[1], "--backend=native")) {
        argv[1] = argv[0];
        return eom_main(argc - 1, argv + 1);
    }
    return eom_main(argc, argv);
}
