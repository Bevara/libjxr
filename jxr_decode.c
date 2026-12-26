/*
 *  jxrlib-facing half of the JPEG XR filter - see jxr_decode.h for why it is a
 *  translation unit of its own.
 */

/* jxrlib's headers only compile with __ANSI__ defined: without it, and off
 * Windows, guiddef.h expands FAR to the 16-bit "_far" keyword and every
 * DEFINE_GUID declaration becomes a syntax error. The library itself is built
 * with the same define. */
#define __ANSI__ 1
#define DISABLE_PERF_MEASUREMENT 1

#include <setjmp.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <JXRGlue.h>

#include "jxr_decode.h"

/* (a size that a 32-bit address space could not hold anyway) */
#define JXR_MAX_PIXELS (256u * 1024 * 1024)

typedef struct
{
	PKFactory *factory;
	struct WMPStream *stream;
	PKImageDecode *decoder;
	PKPixelInfo info;
	unsigned int width, height;
	int colours;       /* 1 grey, 3 RGB, 4 CMYK */
	int alpha;         /* 1 when an opacity follows the colours of each pixel */
	int premultiplied; /* the colours are multiplied by it already */
	/* kept here rather than on the stack, so that an assertion that unwinds
	 * the decoder does not lose them */
	unsigned char *scratch, *rgb;
	int as_is;         /* the samples stay as they are, in rgb */
} Reader;

static void reader_close(Reader *r)
{
	if (r->decoder)
		r->decoder->Release(&r->decoder);
	else if (r->stream)
		r->stream->Close(&r->stream);
	if (r->factory)
		r->factory->Release(&r->factory);
}

static int reader_open(Reader *r, const unsigned char *data, size_t size)
{
	I32 w = 0, h = 0;

	if (PKCreateFactory(&r->factory, PK_SDK_VERSION) != WMP_errSuccess)
		return JXR_DEC_ERR_MEMORY;
	/* the stream only borrows the caller's bytes; nothing here outlives the call */
	if (r->factory->CreateStreamFromMemory(&r->stream, (void *)data, size) != WMP_errSuccess || PKImageDecode_Create_WMP(&r->decoder) != WMP_errSuccess)
		return JXR_DEC_ERR_MEMORY;
	if (r->decoder->Initialize(r->decoder, r->stream) != WMP_errSuccess)
		return JXR_DEC_ERR_BITSTREAM;
	if (r->decoder->GetSize(r->decoder, &w, &h) != WMP_errSuccess || w <= 0 || h <= 0 || (unsigned)w > JXR_MAX_PIXELS / (unsigned)h)
		return JXR_DEC_ERR_BITSTREAM;
	r->info.pGUIDPixFmt = &r->decoder->guidPixFormat;
	if (PixelFormatLookup(&r->info, LOOKUP_FORWARD) != WMP_errSuccess)
		return JXR_DEC_ERR_PIXFMT;

	r->width = (unsigned int)w;
	r->height = (unsigned int)h;
	r->alpha = !!(r->info.grBit & PK_pixfmtHasAlpha);
	r->premultiplied = !!(r->info.grBit & PK_pixfmtPreMul);
	switch (r->info.cfColorFormat)
	{
	case Y_ONLY:
		r->colours = 1;
		break;
	case CMYK:
		r->colours = 4;
		break;
	case NCOMPONENT:
		/* three are RGB and four are CMYK, or close to it, with a profile of their own */
		r->colours = (int)r->info.cChannel - r->alpha;
		if (r->colours != 3 && r->colours != 4)
			return JXR_DEC_ERR_PIXFMT;
		break;
	default:
		r->colours = 3;
	}
	return JXR_DEC_OK;
}

/* One pixel of 8-bit samples, colours then alpha, to RGB. */
static void pixel_to_rgb(const Reader *r, const unsigned char *s, unsigned char *to)
{
	unsigned int c[3], i;

	switch (r->colours)
	{
	case 1:
		c[0] = c[1] = c[2] = s[0];
		break;
	case 4:
		/* no profile: the inks are subtracted from white, and black from all three */
		for (i = 0; i < 3; i++)
			c[i] = ((255u - s[i]) * (255u - s[3]) + 127) / 255;
		break;
	default:
		c[0] = s[0];
		c[1] = s[1];
		c[2] = s[2];
	}
	if (r->alpha)
	{
		const unsigned int a = s[r->colours];
		for (i = 0; i < 3; i++)
		{
			if (r->premultiplied)
				c[i] = c[i] + 255u - a > 255u ? 255u : c[i] + 255u - a;
			else
				c[i] = (c[i] * a + 255u * (255u - a) + 127) / 255;
		}
	}
	to[0] = (unsigned char)c[0];
	to[1] = (unsigned char)c[1];
	to[2] = (unsigned char)c[2];
}

/* Integers of 8 and 16 bits are read as they are, whatever their number. The
 * other formats (fixed and floating point, packed RGB, black and white) go
 * through jxrlib's converter, which has one target for each of them. The
 * converter is given no file extension: with ".bmp", which JxrDecApp passes
 * for its BMP output, it silently targets BGR instead of the RGB asked for. */
static int reader_decode(Reader *r)
{
	static const PKPixelFormatGUID *const targets[] = {&GUID_PKPixelFormat24bppRGB, &GUID_PKPixelFormat32bppRGBA, &GUID_PKPixelFormat8bppGray};
	static const int target_size[] = {3, 4, 1};
	const BITDEPTH_BITS depth = r->info.bdBitDepth;
	const int plain = (depth == BD_8 || depth == BD_16) && !IsEqualGUID(r->info.pGUIDPixFmt, &GUID_PKPixelFormat32bppRGBE);
	const int samples = r->colours + r->alpha;
	const int bgr = plain && (r->info.grBit & PK_pixfmtBGR);
	PKFormatConverter *converter = NULL;
	size_t pixel, stride, x, y;
	unsigned long long bytes;
	unsigned char s[5];
	PKRect rect;
	int ret = JXR_DEC_ERR_DECODE, i, step;
	ERR err;

	/* what JxrDecApp fills in before it touches the image: left at zero, the
	 * frame would be cropped to nothing. bRGB is left as the container set
	 * it, from the pixel format. */
	r->decoder->WMP.wmiSCP.uAlphaMode = r->alpha ? 2 : 0;
	r->decoder->WMP.wmiSCP.bVerbose = FALSE;
	r->decoder->WMP.bIgnoreOverlap = FALSE;
	r->decoder->WMP.wmiI.cfColorFormat = r->info.cfColorFormat;
	r->decoder->WMP.wmiI.bdBitDepth = depth;
	r->decoder->WMP.wmiI.cBitsPerUnit = r->info.cbitUnit;
	r->decoder->WMP.wmiI.cThumbnailWidth = r->decoder->WMP.wmiI.cWidth;
	r->decoder->WMP.wmiI.cThumbnailHeight = r->decoder->WMP.wmiI.cHeight;
	r->decoder->WMP.wmiI.bSkipFlexbits = FALSE;
	r->decoder->WMP.wmiI.cROILeftX = 0;
	r->decoder->WMP.wmiI.cROITopY = 0;
	r->decoder->WMP.wmiI.cROIWidth = r->width;
	r->decoder->WMP.wmiI.cROIHeight = r->height;
	r->decoder->WMP.wmiI.oOrientation = O_NONE;
	r->decoder->WMP.wmiI.cPostProcStrength = 0;

	/* the converter works in place: room for the wider of the two formats */
	pixel = (r->info.cbitUnit + 7) / 8;
	if (pixel < 4)
		pixel = 4;
	/* (and for the whole macroblocks that the decoder writes) */
	bytes = ((unsigned long long)r->height + 16) * (((unsigned long long)r->width + 16) * pixel);
	if (bytes > SIZE_MAX / 2)
		return JXR_DEC_ERR_MEMORY;
	stride = (size_t)r->width * pixel;
	r->scratch = (unsigned char *)calloc(1, (size_t)bytes);
	if (!r->as_is)
		r->rgb = (unsigned char *)malloc((size_t)r->width * r->height * 3);
	if (!r->scratch || (!r->as_is && !r->rgb))
		return JXR_DEC_ERR_MEMORY;

	if (r->as_is && (!plain || r->alpha || (r->colours != 1 && r->colours != 3) || r->info.cbitUnit != (unsigned)samples * (depth == BD_16 ? 16 : 8)))
		return JXR_DEC_ERR_PIXFMT;
	rect.X = rect.Y = 0;
	rect.Width = (I32)r->width;
	rect.Height = (I32)r->height;
	if (plain)
	{
		pixel = r->info.cbitUnit / 8;
		step = depth == BD_16 ? 2 : 1;
		err = r->decoder->Copy(r->decoder, &rect, r->scratch, (U32)stride);
	}
	else
	{
		for (i = 0; i < 3; i++)
		{
			if (PKCodecFactory_CreateFormatConverter(&converter) != WMP_errSuccess)
				return JXR_DEC_ERR_MEMORY;
			if (converter->Initialize(converter, r->decoder, NULL, *targets[i]) == WMP_errSuccess)
				break;
			converter->Release(&converter);
			converter = NULL;
		}
		if (i == 3 || target_size[i] != samples)
		{
			ret = JXR_DEC_ERR_PIXFMT;
			goto done;
		}
		pixel = (size_t)target_size[i];
		step = 1;
		err = converter->Copy(converter, &rect, r->scratch, (U32)stride);
	}
	if (err != WMP_errSuccess)
		goto done;
	if (r->as_is)
	{
		/* packed in place: the lines of the decoder are longer */
		for (y = 0; y < r->height; y++)
			memmove(r->scratch + y * r->width * pixel, r->scratch + y * stride, r->width * pixel);
		for (x = 0; bgr && x < (size_t)r->width * r->height; x++)
			for (i = 0; i < step; i++)
			{
				unsigned char *p = r->scratch + x * pixel + i;
				const unsigned char blue = p[0];
				p[0] = p[2 * step];
				p[2 * step] = blue;
			}
		ret = JXR_DEC_OK;
		goto done;
	}

	for (y = 0; y < r->height; y++)
	{
		const unsigned char *from = r->scratch + y * stride;
		unsigned char *to = r->rgb + y * r->width * 3;
		for (x = 0; x < r->width; x++, from += pixel, to += 3)
		{
			if (step == 1)
				memcpy(s, from, (size_t)samples);
			else
				for (i = 0; i < samples; i++)
					s[i] = (unsigned char)(((from[2 * i] | from[2 * i + 1] << 8) * 255u + 32767) / 65535);
			if (bgr)
			{
				const unsigned char blue = s[0];
				s[0] = s[2];
				s[2] = blue;
			}
			pixel_to_rgb(r, s, to);
		}
	}
	ret = JXR_DEC_OK;

done:
	if (converter)
		converter->Release(&converter);
	return ret;
}

/* (what jxrlib allocated before it failed an assertion is lost: it has no
 * owner that could be asked, and its state is not one to release from) */
static jmp_buf assertion;
static int reading;

void jxr_assertion_failed(void)
{
	if (reading)
		longjmp(assertion, 1);
}

void jxr_decode_free(unsigned char *buffer)
{
	free(buffer);
}

static int decode(const unsigned char *data, size_t size, int as_is, unsigned char **out, unsigned int *width, unsigned int *height, unsigned int *comps, unsigned int *bytes)
{
	static Reader r;
	int ret;

	memset(&r, 0, sizeof(r));
	r.as_is = as_is;
	if (setjmp(assertion))
		ret = JXR_DEC_ERR_BITSTREAM;
	else
	{
		reading = 1;
		ret = reader_open(&r, data, size);
		if (ret == JXR_DEC_OK)
			ret = reader_decode(&r);
		reader_close(&r);
	}
	reading = 0;
	if (as_is)
	{
		unsigned char *samples = r.scratch;
		r.scratch = r.rgb;
		r.rgb = samples;
	}
	free(r.scratch);
	if (ret == JXR_DEC_OK)
	{
		if (as_is)
		{
			*comps = (unsigned int)r.colours;
			*bytes = r.info.bdBitDepth == BD_16 ? 2 : 1;
		}
		*out = r.rgb;
		*width = r.width;
		*height = r.height;
	}
	else
		free(r.rgb);
	memset(&r, 0, sizeof(r));
	return ret;
}

int jxr_decode_rgb(const unsigned char *data, size_t size,
                   unsigned char **out, unsigned int *width, unsigned int *height)
{
	return decode(data, size, 0, out, width, height, NULL, NULL);
}

int jxr_decode_samples(const unsigned char *data, size_t size, unsigned char **out,
                       unsigned int *width, unsigned int *height, unsigned int *comps, unsigned int *bytes)
{
	return decode(data, size, 1, out, width, height, comps, bytes);
}
