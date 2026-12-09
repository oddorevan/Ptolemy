#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { jpeg_message_size = 256 };
typedef struct jpeg_reader jpeg_reader;
typedef struct jpeg_writer jpeg_writer;
typedef struct { int width, height, components, source_width, source_height; } jpeg_size;

jpeg_reader *open_jpeg(const wchar_t *path, int preview, jpeg_size *size, char *error);
int crop_jpeg(jpeg_reader *reader, unsigned *x, unsigned *width, char *error);
int skip_jpeg(jpeg_reader *reader, unsigned count, char *error);
int read_jpeg_row(jpeg_reader *reader, unsigned char *row, char *error);
int finish_jpeg_read(jpeg_reader *reader, char *error);
void close_jpeg(jpeg_reader *reader);

jpeg_writer *create_jpeg(const wchar_t *path, int width, int height, char *error);
int write_jpeg_row(jpeg_writer *writer, const unsigned char *row, char *error);
int finish_jpeg(jpeg_writer *writer, char *error);
void close_jpeg_writer(jpeg_writer *writer);

#ifdef __cplusplus
}
#endif

