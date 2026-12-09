/**
 * @file record_path.c
 * @brief Share the recording filename grammar between directory scans and CDC.
 */
#include "factory.h"

#include <string.h>

unsigned factory_record_number(const char *name, bool partial)
{
    if (!name || strncmp(name, "rec_", 4) != 0) {
        return 0;
    }
    unsigned number = 0;
    for (unsigned i = 4; i < 10; ++i) {
        if (name[i] < '0' || name[i] > '9') {
            return 0;
        }
        number = number * 10 + (unsigned)(name[i] - '0');
    }
    const char *suffix = name + 10;
    return strcmp(suffix, ".avi") == 0 || (partial && strcmp(suffix, ".avi.part") == 0) ? number : 0;
}
