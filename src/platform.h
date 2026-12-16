#ifndef SMON_PLATFORM_H
#define SMON_PLATFORM_H

#include <stddef.h>
#include <string.h>

/* Application version string shared across Linux and Windows targets */
#define SMON_VERSION "1.0.0"

/* Portable maximum path buffer length */
#ifdef _WIN32
#define SMON_PATH_MAX 1024
#else
#include <limits.h>
#ifdef PATH_MAX
#define SMON_PATH_MAX PATH_MAX
#else
#define SMON_PATH_MAX 4096
#endif
#endif

/* Case-insensitive string comparison helpers across POSIX, MinGW, and MSVC */
#ifdef _MSC_VER
#define smon_strcasecmp _stricmp
#define smon_strncasecmp _strnicmp
#else
#include <strings.h>
#define smon_strcasecmp strcasecmp
#define smon_strncasecmp strncasecmp
#endif

#endif
