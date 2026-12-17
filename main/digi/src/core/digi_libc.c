/* SPDX-License-Identifier: MIT
 * digi_libc.c - the one libc function the vendored ft8_lib needs beyond what ft8_port.c maps (weak: a C library's
 * own version wins).  memcpy / memset / memmove fall-backs are in the owner's digi_util.c (weak as well).
 */
char *stpcpy(char *d, const char *s);
__attribute__((weak)) char *stpcpy(char *d, const char *s)
{
    while ((*d = *s) != 0) { d++; s++; }
    return d;
}
