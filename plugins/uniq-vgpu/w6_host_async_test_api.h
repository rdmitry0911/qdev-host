/* The fixture links the actual candidate service, never a queue substitute.
 * Weak declarations make the unwired baseline fail explicitly. */
#define QDP_HOST_ASYNC_OPTIONAL 1
#include "../../qdp-host-async.h"
#undef QDP_HOST_ASYNC_OPTIONAL
