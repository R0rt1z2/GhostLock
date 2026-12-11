#ifndef GL_LOG_H
#define GL_LOG_H

#include <stdio.h>

#define info(...)                                                                                \
    do {                                                                                         \
        printf("[*] " __VA_ARGS__);                                                              \
        putchar('\n');                                                                           \
        fflush(stdout);                                                                          \
    } while (0)

#define good(...)                                                                                \
    do {                                                                                         \
        printf("[+] " __VA_ARGS__);                                                              \
        putchar('\n');                                                                           \
        fflush(stdout);                                                                          \
    } while (0)

#define bad(...)                                                                                 \
    do {                                                                                         \
        fprintf(stderr, "[-] " __VA_ARGS__);                                                     \
        fputc('\n', stderr);                                                                     \
    } while (0)

#endif
