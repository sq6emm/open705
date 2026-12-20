/* open705 main/h264/compat (GPL-3.0-or-later): no files; the printf family formats into memory (vlibc.c) */
#ifndef VD_STDIO_H
#define VD_STDIO_H
#include <stddef.h>
#include <stdarg.h>
typedef struct vd_file FILE;
extern FILE *stdin, *stdout, *stderr;
#define EOF (-1)
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#define BUFSIZ 256
int vsnprintf(char *b, size_t n, const char *fmt, va_list ap);
int snprintf(char *b, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int sprintf(char *b, const char *fmt, ...);
int vfprintf(FILE *f, const char *fmt, va_list ap);
int fprintf(FILE *f, const char *fmt, ...);
int printf(const char *fmt, ...);
int fputs(const char *s, FILE *f);
int fputc(int c, FILE *f);
int putchar(int c);
int puts(const char *s);
int fflush(FILE *f);
int sscanf(const char *s, const char *fmt, ...);
FILE *fopen(const char *p, const char *m);
int fclose(FILE *f);
size_t fread(void *b, size_t s, size_t n, FILE *f);
size_t fwrite(const void *b, size_t s, size_t n, FILE *f);
#endif
