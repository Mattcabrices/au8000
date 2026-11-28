/* Provisional fixture program for au-pkg (Agent A). Prints a fixed line. */
#include <stdio.h>
int main(int argc, char **argv) {
    (void)argv;
    printf("au-pkg fixture hello (argc=%d)\n", argc);
    return 0;
}
