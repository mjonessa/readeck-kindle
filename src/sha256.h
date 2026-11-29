#ifndef RK_SHA256_H
#define RK_SHA256_H

/* hex: 64 lowercase hex digits + NUL. Returns 0, or -1 if the file can't be read. */
int sha256_file(const char* path, char hex[65]);

#endif
