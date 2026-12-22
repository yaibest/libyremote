/* The unit tests' few macros: CHECK counts a failure and goes on; each test is a void function listed in main.c. */
#ifndef YR_UNIT_H
#define YR_UNIT_H

#include <stdio.h>
#include <string.h>

extern int unit_failures, unit_checks;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        unit_checks++;                                                                 \
        if (!(cond)) { unit_failures++; fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

#define CHECK_EQ(a, b) CHECK((a) == (b))

#endif
