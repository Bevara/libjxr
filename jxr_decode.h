/*
 *  Minimal C surface over jxrlib, deliberately free of both jxrlib and GPAC
 *  types.
 *
 *  jxrlib's windowsmediaphoto.h does "typedef int Bool;" while gpac/setup.h
 *  declares Bool as an enum, so the two header sets cannot be included in the
 *  same translation unit. Everything that touches jxrlib therefore lives in
 *  jxr_decode.c, and the filter itself only sees this header.
 */

#ifndef _JXR_DECODE_H_
#define _JXR_DECODE_H_

#include <stddef.h>

/* Decodes a whole JPEG XR file to a tightly packed 24-bit RGB buffer, whatever
 * its pixel format:
 *
 * - grey is replicated over the three channels;
 * - CMYK is turned into RGB without a profile, R = (1 - C)(1 - K) and so on;
 * - an alpha channel is blended on white, as the picture would show on a white
 *   page (the colours of a premultiplied format are already scaled by it);
 * - 16-bit, fixed-point, half and floating-point samples are brought to 8
 *   bits, the last three by jxrlib's own converter;
 * - an embedded ICC profile is ignored.
 *
 * On success returns 0, stores a buffer allocated with malloc() in *out (the
 * caller releases it with jxr_decode_free) and its dimensions in *width and
 * *height. On failure returns one of the negative codes below and leaves the
 * output parameters untouched. */
int jxr_decode_rgb(const unsigned char *data, size_t size,
                   unsigned char **out, unsigned int *width, unsigned int *height);

/* The samples as they are, for a filter that puts pieces of a picture together or
 * chooses the contrast itself: comps is 1 (grey) or 3 (R, G, B), bytes 1 or 2 per
 * sample. Other formats are refused. */
int jxr_decode_samples(const unsigned char *data, size_t size, unsigned char **out,
                       unsigned int *width, unsigned int *height, unsigned int *comps, unsigned int *bytes);

void jxr_decode_free(unsigned char *buffer);

/* To be called by the C library's assertion handler: jxrlib asserts on some
 * damaged files, and the picture should be refused rather than the module
 * aborted. Returns when no picture is being read. */
void jxr_assertion_failed(void);

#define JXR_DEC_OK              0
#define JXR_DEC_ERR_MEMORY     -1
#define JXR_DEC_ERR_BITSTREAM  -2   /* not a JPEG XR file, or a broken one */
#define JXR_DEC_ERR_PIXFMT     -3   /* five colours or more: no meaning without their profile */
#define JXR_DEC_ERR_DECODE     -4   /* the image data itself failed to decode */

#endif
