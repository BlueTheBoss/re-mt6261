#ifndef VERSION_H
#define VERSION_H

/* Build identity. The firmware Makefile passes -DGIT_HASH and
 * -DBUILD_DATE (see VER_DEFS there); host builds (simulator) and
 * standalone compiles fall back to these values so every consumer
 * of version.h links everywhere. */

#ifndef GIT_HASH
#define GIT_HASH "unknown"
#endif
#ifndef BUILD_DATE
#define BUILD_DATE "unknown"
#endif

#endif /* VERSION_H */
