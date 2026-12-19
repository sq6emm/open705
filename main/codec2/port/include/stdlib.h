/* open705 - freestanding <stdlib.h> for the codec2 port: the heap is port/c2_port.c (one arena given by the caller) */
#ifndef C2P_STDLIB_H
#define C2P_STDLIB_H
#include <stddef.h>
void *malloc(size_t), *calloc(size_t, size_t), *realloc(void *, size_t);
void free(void *);
void exit(int) __attribute__((noreturn));
void abort(void) __attribute__((noreturn));
int abs(int);
long labs(long);
int atoi(const char *);
double atof(const char *);
int rand(void);
void srand(unsigned);
#define RAND_MAX 32767
#endif
