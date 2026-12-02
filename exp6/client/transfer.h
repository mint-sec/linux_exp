#ifndef EXP6_CLIENT_TRANSFER_H
#define EXP6_CLIENT_TRANSFER_H

struct client;

int cl_upload(struct client *c, const char *local, const char *remote);
int cl_download(struct client *c, const char *remote, const char *local);

#endif /* EXP6_CLIENT_TRANSFER_H */
