/* Candidate bounded health tap for an already qualified QMU body.
 * It is not yet wired to the QMU callback or a formatter. */
#ifndef UVG_LOG_HEALTH_H
#define UVG_LOG_HEALTH_H
#include <stdbool.h>
#include <stddef.h>

/* Returns false and leaves outputs untouched for an unqualified input. A
 * successful call searches all kept bytes, including embedded NUL. The caller
 * decides whether the body was actually established by its formatter. */
bool qdp_qmu_health_kept_v1(const void *body, size_t kept_len,
                            char *banner, size_t banner_cap, bool *restart);
#endif
