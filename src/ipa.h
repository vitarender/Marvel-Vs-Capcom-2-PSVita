/* .ipa archive unpacker interface. */
#ifndef IPA_H
#define IPA_H

#include <stddef.h>
#include <stdint.h>

/* progress: `name` is the file being written (NULL at the end) */
typedef void (*ipa_progress_fn)(const char *name, uint64_t done, uint64_t total);

/* Looks for an .ipa holding Payload/MarvelCap2Us.app in DATA_DIR (then the ur0:
 * folder) and unpacks the bundle into `dest` (DATA_DIR "/MarvelCap2Us.app").
 * Returns 1 when unpacked, 0 when there is no such .ipa, -1 with `err` set. */
int ipa_unpack(const char *dest, ipa_progress_fn progress, char *err, size_t errlen);

#endif
