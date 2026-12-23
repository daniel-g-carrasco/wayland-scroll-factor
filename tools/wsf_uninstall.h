#ifndef WSF_UNINSTALL_H
#define WSF_UNINSTALL_H

#include <stdbool.h>

/* Keep the session lock from preparation through cleanup. */
struct wsf_removal;
struct wsf_removal *wsf_removal_prepare(const char *prefix, int count, char **libraries);
bool wsf_removal_apply(const struct wsf_removal *removal);
void wsf_removal_free(struct wsf_removal *removal);

#endif
