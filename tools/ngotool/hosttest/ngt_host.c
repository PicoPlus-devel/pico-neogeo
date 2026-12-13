/*
 * ngoTool's converter on Linux: the command line of ngoTool.exe (ngt_cli.h)
 * on the same code, for tests against hosttest/ng_host and ngotool.pyz.
 */
#include <stdio.h>

#include "ngt_cli.h"

static void out(void *ctx, const char *line)
{
    (void)ctx;
    puts(line);
    fflush(stdout);
}

int main(int argc, char **argv)
{
    return ngt_cli(argc, argv, out, NULL);
}
