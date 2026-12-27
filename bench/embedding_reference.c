/* GCC control for embedding_dot.sb. Keep 100,000 real calls even though
   the vectors are identical from one iteration to the next. */
#include <stddef.h>
#include <stdio.h>

__attribute__((noipa))
static double score(const double *a, const double *b, size_t n) {
    double x = 0, y = 0, z = 0, w = 0;
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        x += a[i] * b[i];
        y += a[i + 1] * b[i + 1];
        z += a[i + 2] * b[i + 2];
        w += a[i + 3] * b[i + 3];
    }
    double sum = (x + y) + (z + w);
    for (; i < n; i++) sum += a[i] * b[i];
    return sum;
}

int main(void) {
    double a[768], b[768], sum = 0;
    for (int i = 0; i < 768; i++) {
        a[i] = 1;
        b[i] = 0.5;
    }
    for (int i = 0; i < 100000; i++) sum += score(a, b, 768);
    printf("%g\n", sum);
}
