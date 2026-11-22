#ifndef FILESYSTEM_PATH_H
#define FILESYSTEM_PATH_H

#include "ff.h"
#include "text_encoding.h"

/* Sole filesystem owner only; the conversion workspace is shared. */
TextResult filesystem_path_encode(const char *source, TCHAR *destination, size_t capacity);
TextResult filesystem_path_decode(const TCHAR *source, char *destination, size_t capacity);

#endif
