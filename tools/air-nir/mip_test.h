// NullMoth NVIDIA driver for macOS
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// mip_test.h (round 27): generateMipmapsForTexture over every slice, the MetalAbyss finding texture_array_mipmaps (a 2D
// array's layer 1 read 0 at level 1 with 3.0.51, whose plugin blitted layer 0's chain only). Run by name only ("mipmaps"),
// never by "render" or "compute"; no shader is made, only blits.
//
//   mipmaps   three RGBA8Unorm private textures, every level first filled with a sentinel (0x11) and level 0 of every
//             slice with a colour of its own, then generateMipmapsForTexture and every level of every slice read back:
//             - a 2D array of 3 layers, 8x8, 4 levels: each layer constant, so every level of layer l must hold layer l's
//               colour (layer 1 is MetalAbyss's case)
//             - a 3D texture 8x8x4, 4 levels: each z slice constant, so level 1's two slices are the means of slices
//               0-1 and 2-3, level 2's one slice the mean of those (a linear filter halves the depth with the width and
//               height; the values are chosen so every mean is exact)
//             - a cube, 4x4, 3 levels: each face constant, every level of face f its colour
//             Each texel within 1 of the expected value (the filter's rounding); exit as plugin_run's.
//
// Included by plugin_run.m after fallback_test.h.

struct mip_case {
   const char *name;
   MTLTextureType type;
   unsigned w, h, d, slices, levels;
};

/* the colour level 0 of slice s holds (z for the 3D texture) */
static void
mip_colour(const struct mip_case *k, unsigned s, uint8_t *c)
{
   if (k->type == MTLTextureType3D) {
      static const uint8_t r[4] = { 40, 80, 120, 160 }, g[4] = { 215, 175, 135, 95 };
      c[0] = r[s], c[1] = g[s], c[2] = 30, c[3] = 255;
   } else {
      c[0] = (uint8_t)(20 + 35 * s), c[1] = (uint8_t)(200 - 23 * s), c[2] = (uint8_t)(193 - 61 * (s & 1)), c[3] = 255;
   }
}

/* the colour level m, slice s must hold */
static void
mip_want(const struct mip_case *k, unsigned m, unsigned s, uint8_t *c)
{
   if (k->type != MTLTextureType3D || m == 0) {
      mip_colour(k, s, c);
      return;
   }
   /* the 3D texture: level 1's slice s is the mean of level 0's 2s and 2s+1; level 2 and after the mean of level 1's */
   uint8_t a[4], b[4];
   if (m == 1) {
      mip_colour(k, 2 * s, a);
      mip_colour(k, 2 * s + 1, b);
   } else {
      mip_want(k, 1, 0, a);
      mip_want(k, 1, 1, b);
   }
   for (unsigned i = 0; i < 4; i++)
      c[i] = (uint8_t)((a[i] + b[i]) / 2);
}

static enum outcome
run_mip_test(void)
{ @autoreleasepool {
   static const struct mip_case cases[] = {
      { "2d-array", MTLTextureType2DArray, 8, 8, 1, 3, 4 },
      { "3d", MTLTextureType3D, 8, 8, 4, 4, 4 },
      { "cube", MTLTextureTypeCube, 4, 4, 1, 6, 3 },
   };
   const char *name = "mipmaps";
   char why[512] = "";
   bool ok = true;
   for (unsigned ci = 0; ok && ci < sizeof cases / sizeof *cases; ci++) {
      const struct mip_case *k = &cases[ci];
      MTLTextureDescriptor *td = [MTLTextureDescriptor new];
      td.textureType = k->type;
      td.pixelFormat = MTLPixelFormatRGBA8Unorm;
      td.width = k->w;
      td.height = k->h;
      td.depth = k->type == MTLTextureType3D ? k->d : 1;
      td.arrayLength = k->type == MTLTextureType2DArray ? k->slices : 1;
      td.mipmapLevelCount = k->levels;
      td.storageMode = MTLStorageModePrivate;
      td.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
      id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
      [td release];
      if (!tex) {
         ok = false, snprintf(why, sizeof why, "%s: texture not made", k->name);
         break;   /* never blitted with a texture that was not made */
      }
      /* staging: every (level, slice) image one after the other, the sentinel first, level 0 the slices' colours */
      const unsigned nimg = k->type == MTLTextureType3D ? 1 : k->slices;
      size_t total = 0;
      for (unsigned m = 0; m < k->levels; m++) {
         const unsigned w = k->w >> m ? k->w >> m : 1, h = k->h >> m ? k->h >> m : 1;
         const unsigned d = k->type == MTLTextureType3D ? (k->d >> m ? k->d >> m : 1) : 1;
         total += (size_t)nimg * w * h * d * 4;
      }
      id<MTLBuffer> up = [dev newBufferWithLength:total options:MTLResourceStorageModeShared];
      id<MTLBuffer> back = [dev newBufferWithLength:total options:MTLResourceStorageModeShared];
      if (!up || !back) {
         ok = false, snprintf(why, sizeof why, "%s: staging buffers not made", k->name);
         [tex release];
         [up release];
         [back release];
         break;
      }
      memset(up.contents, 0x11, total);
      memset(back.contents, 0xee, total);
      {
         uint8_t *p = up.contents;
         for (unsigned s = 0; s < k->slices; s++) {   /* level 0 comes first: slice s (z for the 3D texture) */
            uint8_t c[4];
            mip_colour(k, s, c);
            for (unsigned t = 0; t < k->w * k->h; t++)
               memcpy(p + ((size_t)s * k->w * k->h + t) * 4, c, 4);
         }
      }
      id<MTLCommandBuffer> cb = [queue commandBuffer];
      id<MTLBlitCommandEncoder> be = [cb blitCommandEncoder];
      size_t off = 0;
      for (unsigned m = 0; m < k->levels; m++) {
         const unsigned w = k->w >> m ? k->w >> m : 1, h = k->h >> m ? k->h >> m : 1;
         const unsigned d = k->type == MTLTextureType3D ? (k->d >> m ? k->d >> m : 1) : 1;
         for (unsigned s = 0; s < nimg; s++) {
            [be copyFromBuffer:up sourceOffset:off sourceBytesPerRow:(NSUInteger)w * 4 sourceBytesPerImage:(NSUInteger)w * h * 4
                    sourceSize:MTLSizeMake(w, h, d) toTexture:tex destinationSlice:s destinationLevel:m destinationOrigin:MTLOriginMake(0, 0, 0)];
            off += (size_t)w * h * d * 4;
         }
      }
      [be generateMipmapsForTexture:tex];
      off = 0;
      for (unsigned m = 0; m < k->levels; m++) {
         const unsigned w = k->w >> m ? k->w >> m : 1, h = k->h >> m ? k->h >> m : 1;
         const unsigned d = k->type == MTLTextureType3D ? (k->d >> m ? k->d >> m : 1) : 1;
         for (unsigned s = 0; s < nimg; s++) {
            [be copyFromTexture:tex sourceSlice:s sourceLevel:m sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, d)
                       toBuffer:back destinationOffset:off destinationBytesPerRow:(NSUInteger)w * 4 destinationBytesPerImage:(NSUInteger)w * h * 4];
            off += (size_t)w * h * d * 4;
         }
      }
      [be endEncoding];
      if (!submit(cb, name, why, sizeof why)) {
         ok = false;
      } else {
         if (corrupt)   /* PLUGIN_RUN_CORRUPT: the check must see one changed texel */
            ((uint8_t *)back.contents)[total - 2] ^= 0x40;
         /* every texel of every (level, slice) against the expected colour */
         const uint8_t *p = back.contents;
         unsigned bad = 0;
         off = 0;
         for (unsigned m = 0; m < k->levels; m++) {
            const unsigned w = k->w >> m ? k->w >> m : 1, h = k->h >> m ? k->h >> m : 1;
            const unsigned d = k->type == MTLTextureType3D ? (k->d >> m ? k->d >> m : 1) : 1;
            for (unsigned s = 0; s < nimg; s++)
               for (unsigned z = 0; z < d; z++)
                  for (unsigned t = 0; t < w * h; t++) {
                     uint8_t c[4];
                     mip_want(k, m, k->type == MTLTextureType3D ? z : s, c);
                     const uint8_t *g = p + off + (((size_t)s * d + z) * w * h + t) * 4;
                     bool same = true;
                     for (unsigned i = 0; i < 4; i++)
                        same &= abs((int)g[i] - (int)c[i]) <= 1;
                     if (!same && bad++ == 0)
                        snprintf(why, sizeof why, "%s: level %u %s %u texel %u: (%u, %u, %u, %u), want (%u, %u, %u, %u)", k->name, m,
                                 k->type == MTLTextureType3D ? "z" : "slice", k->type == MTLTextureType3D ? z : s, t, g[0], g[1], g[2], g[3],
                                 c[0], c[1], c[2], c[3]);
                  }
            off += (size_t)nimg * w * h * d * 4;
         }
         if (bad) {
            ok = false;
            const size_t n = strlen(why);
            snprintf(why + n, sizeof why - n, " (%u texels differ)", bad);
         } else
            printf("  %s: %u levels of %u %s as expected\n", k->name, k->levels, k->slices,
                   k->type == MTLTextureType3D ? "z slices" : "slices");
      }
      [tex release];
      [up release];
      [back release];
   }
   printf("%-16s %s %s\n", name, ok ? "PASS    " : "FAIL    ", ok ? "" : why);
   fprintf(tsv, "%s\tblit\t%s\t\t\t\t\t\t0\t%s\n", name, ok ? "PASS" : "FAIL", ok ? "" : why);
   fflush(stdout);
   fflush(tsv);
   return ok ? PASS : FAIL;
} }
