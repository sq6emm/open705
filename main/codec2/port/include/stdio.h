/* open705 - freestanding <stdio.h> for the codec2 port: codec2 prints diagnostics to stderr and can read optional files; in
 * the firmware both go nowhere (port/c2_port.c: the printf family discards, fopen fails). */
#ifndef C2P_STDIO_H
#define C2P_STDIO_H
#include <stddef.h>
#include <stdarg.h>
typedef struct c2p_file FILE;
extern FILE *const stderr, *const stdout, *const stdin;
#define EOF (-1)
int printf(const char *, ...), fprintf(FILE *, const char *, ...), sprintf(char *, const char *, ...);
int snprintf(char *, size_t, const char *, ...), vfprintf(FILE *, const char *, va_list), fputs(const char *, FILE *), putchar(int);
int fflush(FILE *), fclose(FILE *), feof(FILE *), fgetc(FILE *), fscanf(FILE *, const char *, ...), sscanf(const char *, const char *, ...);
FILE *fopen(const char *, const char *);
size_t fread(void *, size_t, size_t, FILE *), fwrite(const void *, size_t, size_t, FILE *);
char *fgets(char *, int, FILE *);
#endif
