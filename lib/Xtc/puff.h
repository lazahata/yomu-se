/* puff.h
  Copyright (C) 2002-2013 Mark Adler, all rights reserved
  version 2.3, 21 Jan 2013

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the author be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.

  Mark Adler    madler@alumni.caltech.edu
 */


/*
 * See puff.c for purpose and usage.
 *
 * Vendored from https://github.com/madler/zlib/tree/master/contrib/puff
 * for XTC page decompression (raw DEFLATE, no zlib/gzip wrapper). Chosen over
 * zlib's inflate for its tiny footprint (~4K code, <2K stack, no heap use) since
 * decode speed is not the bottleneck here (e-ink refresh dominates page turns).
 *
 * Altered from upstream: puff_stream() inflates from a refill callback so the
 * compressed page does not have to sit in a single heap allocation.
 */
#ifndef NIL
#  define NIL ((unsigned char *)0)      /* for no output option */
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Read compressed bytes into buf (capacity cap). Return bytes written, 0 on
 * end of input, or a negative value on I/O error. */
typedef int (*puff_refill_fn)(unsigned char *buf, unsigned long cap, void *user);

/* Inflate raw DEFLATE pulled through refill() into caller-provided inbuf,
 * avoiding a single allocation for the whole compressed stream. */
int puff_stream(unsigned char *dest, unsigned long *destlen,
                puff_refill_fn refill, void *user,
                unsigned char *inbuf, unsigned long inbufcap);

#ifdef __cplusplus
}
#endif
