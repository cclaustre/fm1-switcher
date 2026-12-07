// PC build of the slot store: miniz's declarations from the downloaded miniz.c
// (v1.14, same tdefl/tinfl API as the ESP32-S3 ROM's v1.15). The include path
// gives the folder that holds miniz.c.
#ifndef SLOTSTORE_TEST_MINIZ_H
#define SLOTSTORE_TEST_MINIZ_H
#define MINIZ_NO_STDIO
#define MINIZ_NO_TIME
#define MINIZ_NO_ARCHIVE_APIS
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#define MINIZ_HEADER_FILE_ONLY
#include "miniz.c"
#undef MINIZ_HEADER_FILE_ONLY
#endif
