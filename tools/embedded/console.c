/* One request on standard input, UTF-8 output on standard output. */
#include "include/SubProgram.h"
#include <stdio.h>

int main(void) {
    size_t n = fread(sub_input(), 1, 65536, stdin);
    if (n == 65536 && fgetc(stdin) != EOF) return 64;
    if (ferror(stdin)) return 74;
    int status = sub_run((unsigned)n);
    size_t len = sub_output_len();
    if (fwrite(sub_output(), 1, len, stdout) != len || fflush(stdout)) return 74;
    return status;
}
