#ifndef INFINFS_STRING_H
#define INFINFS_STRING_H

#include <stddef.h>

int strcmp(const char *a, const char *b);
char *strrchr(const char *s, int c);
size_t strlen(const char *s);
void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);

#endif
