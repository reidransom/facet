#include "premap.h"
#include "optparse.h"

#include <stdio.h>

static void print_usage(FILE *stream) {
    fprintf(stream,
            "Usage: premap [OPTIONS] <INPUT_DIR>\n"
            "\n"
            "Options:\n"
            "  -h, --help     Show this help message and exit\n"
            "  -V, --version  Show version information and exit\n");
}

int main(int argc, char **argv) {
    static const struct optparse_long longopts[] = {
        {"help", 'h', OPTPARSE_NONE},
        {"version", 'V', OPTPARSE_NONE},
        {0, 0, OPTPARSE_NONE}
    };

    (void)argc;

    struct optparse options;
    optparse_init(&options, argv);

    int opt;
    while ((opt = optparse_long(&options, longopts, NULL)) != -1) {
        switch (opt) {
        case 'h':
            print_usage(stdout);
            return PM_EXIT_OK;
        case 'V':
            printf("premap %s\n", PREMAP_VERSION_STRING);
            return PM_EXIT_OK;
        case '?':
            fprintf(stderr, "premap: %s\n", options.errmsg);
            return PM_EXIT_USAGE;
        default:
            fprintf(stderr, "premap: unexpected option\n");
            return PM_EXIT_USAGE;
        }
    }

    char *input_dir = optparse_arg(&options);
    if (input_dir == NULL) {
        print_usage(stderr);
        return PM_EXIT_USAGE;
    }

    fprintf(stderr, "premap: pipeline not yet implemented (input: %s)\n", input_dir);
    return PM_EXIT_ERR;
}
