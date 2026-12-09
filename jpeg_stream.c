#include "jpeg_stream.h"

#include <setjmp.h>
#include <share.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <jpeglib.h>

/* libjpeg's non-local error exit must stay inside C, below C++ RAII frames. */
typedef struct {
    struct jpeg_error_mgr base;
    char message[JMSG_LENGTH_MAX];
    jmp_buf jump;
} jpeg_errors;

struct jpeg_reader {
    struct jpeg_decompress_struct decoder;
    jpeg_errors errors;
    FILE *file;
};

struct jpeg_writer {
    struct jpeg_compress_struct encoder;
    jpeg_errors errors;
    FILE *file;
};

static void report(char *error, const char *message) {
    snprintf(error, jpeg_message_size, "%s", message);
}

static void jpeg_failed(j_common_ptr context) {
    jpeg_errors *errors = (jpeg_errors *)context->err;
    context->err->format_message(context, errors->message);
    longjmp(errors->jump, 1);
}

static void jpeg_warning(j_common_ptr context, int level) {
    if (level < 0) jpeg_failed(context);
}

static struct jpeg_error_mgr *setup_errors(jpeg_errors *errors) {
    jpeg_std_error(&errors->base);
    errors->base.error_exit = jpeg_failed;
    errors->base.emit_message = jpeg_warning;
    return &errors->base;
}

/* libjpeg-turbo exposes the v8 is_baseline field but does not set it. */
static int has_baseline_frame(FILE *file) {
    if (fgetc(file) != 0xff || fgetc(file) != 0xd8) return 0;
    while (fgetc(file) == 0xff) {
        int marker;
        do {
            marker = fgetc(file);
        } while (marker == 0xff);
        if (marker >= 0xc0 && marker <= 0xcf &&
            marker != 0xc4 && marker != 0xc8 && marker != 0xcc)
            return marker == 0xc0;
        if (marker < 0 || marker == 0 || (marker >= 0xd0 && marker <= 0xda)) return 0;
        if (marker == 0x01) continue;
        int high = fgetc(file);
        int low = fgetc(file);
        if (high < 0 || low < 0) return 0;
        int length = high * 256 + low;
        if (length < 2 || fseek(file, length - 2, SEEK_CUR) != 0) return 0;
    }
    return 0;
}

jpeg_reader *open_jpeg(const wchar_t *path, int preview, jpeg_size *size, char *error) {
    jpeg_reader *reader = calloc(1, sizeof(*reader));
    if (!reader) {
        report(error, "Not enough memory to open the JPEG.");
        return NULL;
    }
    reader->file = _wfsopen(path, L"rb", _SH_DENYWR);
    if (!reader->file) {
        report(error, "Cannot open the source JPEG for reading.");
        close_jpeg(reader);
        return NULL;
    }
    const char *unsupported = "Unsupported JPEG. Use an 8-bit, single-scan baseline RGB or grayscale JPEG.";
    if (!has_baseline_frame(reader->file)) {
        report(error, unsupported);
        close_jpeg(reader);
        return NULL;
    }
    rewind(reader->file);
    reader->decoder.err = setup_errors(&reader->errors);
    if (setjmp(reader->errors.jump)) {
        report(error, reader->errors.message);
        close_jpeg(reader);
        return NULL;
    }
    jpeg_create_decompress(&reader->decoder);
    jpeg_stdio_src(&reader->decoder, reader->file);
    jpeg_read_header(&reader->decoder, TRUE);
    if (reader->decoder.data_precision != 8 ||
        jpeg_has_multiple_scans(&reader->decoder) ||
        (reader->decoder.jpeg_color_space != JCS_GRAYSCALE &&
         reader->decoder.jpeg_color_space != JCS_YCbCr &&
         reader->decoder.jpeg_color_space != JCS_RGB)) {
        report(error, unsupported);
        close_jpeg(reader);
        return NULL;
    }
    reader->decoder.out_color_space = JCS_RGB;
    reader->decoder.scale_denom = preview ? 8U : 1U;
    /* Region edges must decode the same way as the corresponding full-width pixels. */
    reader->decoder.do_fancy_upsampling = FALSE;
    jpeg_start_decompress(&reader->decoder);
    size->width = (int)reader->decoder.output_width;
    size->height = (int)reader->decoder.output_height;
    size->components = reader->decoder.output_components;
    size->source_width = (int)reader->decoder.image_width;
    size->source_height = (int)reader->decoder.image_height;
    return reader;
}

int crop_jpeg(jpeg_reader *reader, unsigned *x, unsigned *width, char *error) {
    if (setjmp(reader->errors.jump)) {
        report(error, reader->errors.message);
        return 0;
    }
    jpeg_crop_scanline(&reader->decoder, x, width);
    return 1;
}

int skip_jpeg(jpeg_reader *reader, unsigned count, char *error) {
    if (setjmp(reader->errors.jump)) {
        report(error, reader->errors.message);
        return 0;
    }
    if (jpeg_skip_scanlines(&reader->decoder, count) == count) return 1;
    report(error, "JPEG ended before the requested rows.");
    return 0;
}

int read_jpeg_row(jpeg_reader *reader, unsigned char *row, char *error) {
    if (setjmp(reader->errors.jump)) {
        report(error, reader->errors.message);
        return 0;
    }
    if (jpeg_read_scanlines(&reader->decoder, &row, 1) == 1) return 1;
    report(error, "JPEG ended before the requested row.");
    return 0;
}

int finish_jpeg_read(jpeg_reader *reader, char *error) {
    if (setjmp(reader->errors.jump)) {
        report(error, reader->errors.message);
        return 0;
    }
    if (jpeg_finish_decompress(&reader->decoder)) return 1;
    report(error, "Could not finish reading the source JPEG.");
    return 0;
}

void close_jpeg(jpeg_reader *reader) {
    if (!reader) return;
    if (reader->decoder.mem) jpeg_destroy_decompress(&reader->decoder);
    if (reader->file) fclose(reader->file);
    free(reader);
}

jpeg_writer *create_jpeg(const wchar_t *path, int width, int height, char *error) {
    jpeg_writer *writer = calloc(1, sizeof(*writer));
    if (!writer) {
        report(error, "Not enough memory to encode the wallpaper.");
        return NULL;
    }
    writer->file = _wfsopen(path, L"wb", _SH_DENYRW);
    if (!writer->file) {
        report(error, "Cannot open a wallpaper output for writing.");
        close_jpeg_writer(writer);
        return NULL;
    }
    writer->encoder.err = setup_errors(&writer->errors);
    if (setjmp(writer->errors.jump)) {
        report(error, writer->errors.message);
        close_jpeg_writer(writer);
        return NULL;
    }
    jpeg_create_compress(&writer->encoder);
    jpeg_stdio_dest(&writer->encoder, writer->file);
    writer->encoder.image_width = (JDIMENSION)width;
    writer->encoder.image_height = (JDIMENSION)height;
    writer->encoder.input_components = 3;
    writer->encoder.in_color_space = JCS_RGB;
    jpeg_set_defaults(&writer->encoder);
    jpeg_set_quality(&writer->encoder, 95, TRUE);
    writer->encoder.comp_info[0].h_samp_factor = 1;
    writer->encoder.comp_info[0].v_samp_factor = 1;
    jpeg_start_compress(&writer->encoder, TRUE);
    return writer;
}

int write_jpeg_row(jpeg_writer *writer, const unsigned char *row, char *error) {
    if (setjmp(writer->errors.jump)) {
        report(error, writer->errors.message);
        return 0;
    }
    JSAMPROW rows[] = { (JSAMPROW)row };
    if (jpeg_write_scanlines(&writer->encoder, rows, 1) == 1) return 1;
    report(error, "Could not write the requested wallpaper row.");
    return 0;
}

int finish_jpeg(jpeg_writer *writer, char *error) {
    if (setjmp(writer->errors.jump)) {
        report(error, writer->errors.message);
        return 0;
    }
    jpeg_finish_compress(&writer->encoder);
    int result = fclose(writer->file);
    writer->file = NULL;
    if (result == 0) return 1;
    report(error, "Could not finish writing the wallpaper file.");
    return 0;
}

void close_jpeg_writer(jpeg_writer *writer) {
    if (!writer) return;
    if (writer->encoder.mem) jpeg_destroy_compress(&writer->encoder);
    if (writer->file) fclose(writer->file);
    free(writer);
}

