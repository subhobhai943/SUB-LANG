#ifndef SUB_NATIVE_STRINGS_H
#define SUB_NATIVE_STRINGS_H

#include <stdint.h>

/* Native strings are immutable and indexed by byte. One read-only table
   per image gives even an escaping character its own stable C string. */
typedef uint8_t NativeByteStrings[256][2];

static inline void native_byte_strings(NativeByteStrings table) {
    for (int i = 0; i < 256; i++) {
        table[i][0] = (uint8_t)i;
        table[i][1] = 0;
    }
}

#endif
