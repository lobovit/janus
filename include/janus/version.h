/*
 * version.h - Janus version and product identity.
 */
#ifndef JANUS_VERSION_H
#define JANUS_VERSION_H

#ifndef JANUS_VERSION
#define JANUS_VERSION "dev"
#endif

#define JANUS_NAME "janus"

#ifdef __cplusplus
extern "C" {
#endif

const char *janus_version_string(void);

#ifdef __cplusplus
}
#endif

#endif /* JANUS_VERSION_H */
