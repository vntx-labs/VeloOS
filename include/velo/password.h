#ifndef VELO_PASSWORD_H
#define VELO_PASSWORD_H

#define VELO_PASSWORD_HASH_SIZE 96

void velo_password_hash(const char *username, const char *password,
                       char out[VELO_PASSWORD_HASH_SIZE]);
int velo_password_verify(const char *username, const char *password,
                         const char *stored_hash);

#endif
