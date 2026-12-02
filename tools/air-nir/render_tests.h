// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// render_tests.h: the render pipelines of tools/air-nir/metal-render through the plugin's own render path (plugin_run.m),
// on either road. Each test is a vertex and a fragment function of one .metal file, drawn into offscreen targets of
// 64x64 (at most four colour attachments and a depth attachment), read back and compared per pixel with a reference the
// CPU computes, within the tolerance the test states. Pixels within 1.5 pixels of a primitive's edge are not compared
// where the primitive does not cover the whole target (which pixels an edge covers is the rasterizer's rule, not the
// shader's).
//
// Included by plugin_run.m after airrun_tests.h (rnd, rndf, struct fcset).

#define RW 64u
#define RH 64u
#define RMAXCOL 4u
#define RMAXBUF 16u
#define RMAXTEX 16u
#define RMAXSAMP 8u
static const float clear_col[4] = { 0.1f, 0.2f, 0.3f, 0.4f };

struct rrun {
   const struct rtest *t;
   id<MTLBuffer> vbuf[RMAXBUF], fbuf[RMAXBUF];   /* vertex and fragment stage buffers, by index */
   id<MTLTexture> ftex[RMAXTEX];
   id<MTLBuffer> tstage[RMAXTEX];                 /* each fragment texture's texels, uploaded before the draw */
   unsigned tw[RMAXTEX], th[RMAXTEX], tbpp[RMAXTEX], tlevels[RMAXTEX];   /* tlevels: mip levels staged (0: one) */
   id<MTLSamplerState> fsamp[RMAXSAMP];
   /* argument buffers: the buffers, textures and samplers a test reaches only through one are made resident
    * (useResource:usage:stages:) and not bound */
   uint32_t vbuf_ab, fbuf_ab, ftex_ab, fsamp_ab;
   unsigned fbuf_off[RMAXBUF];                    /* the offset a fragment buffer is bound at (r_oob_misaligned) */
   id<MTLBuffer> back[RMAXCOL], dback;            /* the attachments, read back */
   id<MTLBuffer> sback;                           /* the stencil, read back (stencil tests) */
   id<MTLTexture> mscol[RMAXCOL];                 /* the multisampled targets the pass draws into (t->samples > 1) */
   uint8_t tex[16 * 16 * 4];                      /* r_texture's texels */
   uint8_t texn[3][16 * 16 * 4];                  /* r_handlechoice's three textures */
   float pal[16][4];                              /* r_buffers' palette */
   uint32_t idx[1000];
   uint8_t abt[12][16 * 16 * 4];                  /* r_argbuf's textures */
   char pre[192];                                 /* what a setup found wrong before the draw (r_argbuf_reuse) */
   id<MTLLibrary> lib;                            /* the test's library (a setup's kernels) */
   id<MTLBuffer> tfac;                            /* a tessellation pipeline's factors (setTessellationFactorBuffer:) */
   id<MTLComputePipelineState> tfac_cps;          /* ... written by this kernel first, one thread per patch, when set */
   id<MTLBuffer> tfac_in;                         /* its buffer(1) */
   id<MTLComputePipelineState> pre_cps;           /* a kernel dispatched before each draw with nothing bound (round 11) */
   unsigned pre_threads;
   id<MTLRenderPipelineState> tile_ps;            /* a tile pipeline dispatched over 16x16 tiles after the draws (r_tile) */
   float tile_g;                                  /* ... its setTileBytes at index 0 */
   float tcp[9 * 8];                              /* r_tess_tri's control points */
   id<MTLBuffer> mind;                            /* round 20: an indirect mesh draw's threadgroup counts */
   char why[256];
};

/* a post-tessellation vertex function's pipeline (round 10): drawn with drawPatches, the factors from setup */
struct rtess {
   unsigned patches, cps, instances;
   MTLTessellationPartitionMode part;
   MTLWinding wind;
   float factor;                     /* every edge and inside factor (a quad patch's), as the setup writes them */
   unsigned segments;                /* what the tessellator makes of it on each edge: integer spacing's segments */
   bool fractional;                  /* fractional spacing: segments of two lengths, placed symmetrically */
   int front;                        /* what [[front_facing]] reads over the patches: 1 true, -1 false */
};

/* round 20: a mesh pipeline (MTLMeshRenderPipelineDescriptor): the rtest's vfn is its mesh function, obj its object
 * function (NULL: none); drawn with drawMeshThreadgroups of `groups` threadgroups of tg threads (with an object stage the
 * object threadgroups), or with drawMeshThreadgroupsWithIndirectBuffer (indirect); the vertex buffers are bound to the
 * object and the mesh stage both. With the road on, the driver's log must name neither function on the SPIR-V road. */
struct rmesh { const char *obj; unsigned groups, tg; bool indirect; };

struct rtest {
   const char *name, *air, *vfn, *ffn;
   MTLPixelFormat col[RMAXCOL];      /* MTLPixelFormatInvalid: none */
   MTLPixelFormat depth;
   MTLPrimitiveType prim;
   unsigned vstart, vcount, instances, base_instance;
   const struct fcset *fc;           /* the fragment function's constants */
   void (*vdesc)(MTLVertexDescriptor *);
   void (*setup)(struct rrun *);
   bool (*check)(struct rrun *);
   const char *tolerance;
   bool spirv_road;                  /* the frontend must refuse it: it passes only on the SPIR-V road */
   bool fc_both;                     /* the vertex function is made with the constants too */
   const char *linked_air, *linked_fn; /* a visible function of another library, linked into the fragment stage */
   const char *road_only;            /* why the SPIR-V road makes no pipeline of it: skipped there */
   bool road;                        /* with the road on, it must take it: the SPIR-V road's pipeline is a failure */
   const struct rtess *tess;         /* a tessellation pipeline */
   void (*pdesc)(MTLRenderPipelineDescriptor *);   /* more of the pipeline's state (blending, ...) */
   const char *needs_env;            /* run only with this variable set to 1 in the environment (skipped otherwise) */
   const char *variant_log;          /* round 13: with the road on, the driver's log must hold this line once the draw ran
                                      * (a pipeline the draw makes, such as a pixel-sampler variant) */
   unsigned samples;                 /* round 13: multisampled colour targets of this many samples, resolved at the end of
                                      * the pass into the targets read back (0: one sample) */
   bool stencil;                     /* round 13: depth is a depth-stencil format whose stencil the draw replaces
                                      * (compare always, write mask 0xff, depth compare always), read back into sback */
   bool needs_cbuf;                  /* round 13: variant_log only with the GL uniform-buffer promotion on (NVMTL_UNIFORM_CBUF
                                      * not 0) */
   const MTLSamplePosition *spos;    /* round 19: the pass's programmable sample positions (samples of them) */
   const struct rmesh *mesh;         /* round 20: a mesh pipeline: vfn the mesh function (plugin_run.m) */
   unsigned views;                   /* round 19: vertex amplification into this many views (maxVertexAmplificationCount,
                                      * setVertexAmplificationCount:viewMappings: view i to layer i) of 2D array targets
                                      * of as many layers, each read back after the one before (back[i]) */
   const char *unless_env;           /* round 26: skipped when this variable is 1 in the environment */
   const char *vair;                 /* round 26: the library of the vertex function (NULL: air's); air's is the fragment's */
};

static id<MTLBuffer>
rbuf(const void *data, size_t n)
{
   id<MTLBuffer> b = [dev newBufferWithLength:n options:MTLResourceStorageModeShared];
   if (!b) {
      fprintf(stderr, "plugin_run: newBufferWithLength:%zu failed\n", n);
      exit(2);
   }
   if (data)
      memcpy(b.contents, data, n);
   return b;
}

static const float quad[12] = { -1, -1, 1, -1, -1, 1, 1, -1, 1, 1, -1, 1 };   /* the whole target, two triangles */

static void
setup_quad(struct rrun *r)
{
   r->vbuf[0] = rbuf(quad, sizeof quad);
}

/* the centre of pixel (px, py): u from the left edge, v from the bottom (Metal's NDC y is up), w from the top */
static float px_u(unsigned px) { return (px + 0.5f) / RW; }
static float px_v(unsigned py) { return 1.0f - (py + 0.5f) / RH; }
static float px_w(unsigned py) { return (py + 0.5f) / RH; }

static const float *
rcol(struct rrun *r, unsigned att, unsigned px, unsigned py)
{
   return (const float *)r->back[att].contents + ((size_t)py * RW + px) * 4;
}

static bool
rwant(struct rrun *r, unsigned att, unsigned px, unsigned py, const float *want, unsigned n, float tol)
{
   const float *got = rcol(r, att, px, py);
   for (unsigned c = 0; c < n; c++) {
      if (!(fabsf(got[c] - want[c]) <= tol) && memcmp(&got[c], &want[c], sizeof got[c])) {   /* or the same bits */
         snprintf(r->why, sizeof r->why, "attachment %u pixel (%u,%u) component %u: %.7g, want %.7g (tolerance %g)", att, px, py,
                  c, got[c], want[c], tol);
         return false;
      }
   }
   return true;
}

/* signed distance in pixels from the pixel centre to the edge a->b of a triangle (positive inside a counter-clockwise
 * triangle in pixel coordinates, y down), and the screen-space barycentrics */
static float
edge_dist(const float *a, const float *b, float x, float y)
{
   const float ex = b[0] - a[0], ey = b[1] - a[1];
   return ((x - a[0]) * ey - (y - a[1]) * ex) / sqrtf(ex * ex + ey * ey);
}

/* 1 inside by more than 1.5 pixels, -1 outside by more than 1.5, 0 near an edge; bary when inside */
static int
tri_where(const float s[3][2], unsigned px, unsigned py, float bary[3])
{
   const float x = px + 0.5f, y = py + 0.5f;
   float d[3];
   const float area = (s[1][0] - s[0][0]) * (s[2][1] - s[0][1]) - (s[2][0] - s[0][0]) * (s[1][1] - s[0][1]);
   const float sign = area > 0 ? -1.0f : 1.0f;
   d[0] = sign * edge_dist(s[1], s[2], x, y);
   d[1] = sign * edge_dist(s[2], s[0], x, y);
   d[2] = sign * edge_dist(s[0], s[1], x, y);
   const float m = fminf(d[0], fminf(d[1], d[2]));
   if (m > 1.5f) {
      const float a = fabsf(area);
      bary[0] = fabsf((s[1][0] - x) * (s[2][1] - y) - (s[2][0] - x) * (s[1][1] - y)) / a;
      bary[1] = fabsf((s[2][0] - x) * (s[0][1] - y) - (s[0][0] - x) * (s[2][1] - y)) / a;
      bary[2] = 1.0f - bary[0] - bary[1];
      return 1;
   }
   return m < -1.5f ? -1 : 0;
}

static void
ndc_to_px(float x, float y, float out[2])
{
   out[0] = (x * 0.5f + 0.5f) * RW;
   out[1] = (0.5f - y * 0.5f) * RH;
}

/* ---- r_stage_in --------------------------------------------------------------------------------------------------- */

struct rs_vertex {
   float pos[2], a3[3], a4[4];
   uint8_t un[4];
   uint16_t h2[2];
   uint8_t ub[4];
};
_Static_assert(sizeof(struct rs_vertex) == 48, "the vertex descriptor's layout");

static void
rs_vdesc(MTLVertexDescriptor *vd)
{
   static const struct { MTLVertexFormat f; unsigned off; } a[] = {
      { MTLVertexFormatFloat2, 0 }, { MTLVertexFormatFloat3, 8 }, { MTLVertexFormatFloat4, 20 },
      { MTLVertexFormatUChar4Normalized, 36 }, { MTLVertexFormatHalf2, 40 }, { MTLVertexFormatUChar4, 44 },
   };
   for (unsigned i = 0; i < 6; i++) {
      vd.attributes[i].format = a[i].f;
      vd.attributes[i].offset = a[i].off;
      vd.attributes[i].bufferIndex = 2;
   }
   vd.layouts[2].stride = sizeof(struct rs_vertex);
   vd.layouts[2].stepFunction = MTLVertexStepFunctionPerVertex;
}

static uint16_t
half_bits(float f)
{
   _Float16 h = (_Float16)f;
   uint16_t b;
   memcpy(&b, &h, 2);
   return b;
}

static void
rs_setup(struct rrun *r)
{
   struct rs_vertex v[6];
   for (unsigned i = 0; i < 6; i++) {
      const float u = quad[2 * i] * 0.5f + 0.5f, w = quad[2 * i + 1] * 0.5f + 0.5f;
      v[i] = (struct rs_vertex) { { quad[2 * i], quad[2 * i + 1] }, { 0.25f + 0.5f * u, 0.75f - 0.5f * w, 0.5f * u + 0.25f * w },
                                  { u, w, 1 - u, 0.5f }, { (uint8_t)(255 * u), (uint8_t)(255 * w), 128, 64 },
                                  { half_bits(0.25f + 0.5f * u), half_bits(0.5f * w) }, { (uint8_t)(200 * u), (uint8_t)(100 * w), 7, 9 } };
   }
   r->vbuf[2] = rbuf(v, sizeof v);
}

static bool
rs_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float u = px_u(px), w = px_v(py);
         const float c0[4] = { 0.25f + 0.5f * u, 0.75f - 0.5f * w, 0.5f * u + 0.25f * w, 0.25f + 0.5f * u };
         const float c1[4] = { u, w, 1 - u, 0.5f };
         const float c2[4] = { u, w, 128 / 255.0f, 64 / 255.0f };
         const float c3[4] = { 200 * u / 256, 100 * w / 256, 0.5f * w, 7 / 16.0f + 9 };
         if (!rwant(r, 0, px, py, c0, 4, 1e-4f) || !rwant(r, 1, px, py, c1, 4, 1e-4f) || !rwant(r, 2, px, py, c2, 4, 1e-4f) ||
             !rwant(r, 3, px, py, c3, 4, 1e-4f))
            return false;
      }
   return true;
}

/* ---- r_instanced -------------------------------------------------------------------------------------------------- */

static void
ri_setup(struct rrun *r)
{
   static const float corner[12] = { 0, 0, 1, 0, 0, 1, 1, 0, 1, 1, 0, 1 };
   r->vbuf[0] = rbuf(corner, sizeof corner);
}

static bool
ri_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const unsigned cx = px / 16, cy = py / 16, iid = cy * 4 + cx;
         if (px % 16 == 0 || px % 16 == 15 || py % 16 == 0 || py % 16 == 15)
            continue;
         const bool drawn = iid >= 2 && iid < 10;
         const float want[4] = { (float)iid, 3, 2, 1 };
         if (!rwant(r, 0, px, py, drawn ? want : clear_col, 4, 0))
            return false;
      }
   return true;
}

/* ---- r_link ------------------------------------------------------------------------------------------------------- */

static bool
rl_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float u = px_u(px), w = px_v(py);
         const float c0[4] = { u, w, 1 - u, 0.5f }, c1[4] = { 2 * w, 0.25f, u + w, 3 - u };
         if (!rwant(r, 0, px, py, c0, 4, 1e-4f) || !rwant(r, 1, px, py, c1, 4, 1e-4f))
            return false;
      }
   return true;
}

/* ---- r_interp ----------------------------------------------------------------------------------------------------- */

static const float rp_pos[12] = { -0.8f, -0.8f, 0, 1, 0.8f * 2, -0.6f * 2, 0, 2, 0, 0.8f * 4, 0, 4 };
static const float rp_val[3] = { 0.5f, 1.0f, 2.0f };

static void
rp_setup(struct rrun *r)
{
   r->vbuf[0] = rbuf(rp_pos, sizeof rp_pos);
   r->vbuf[1] = rbuf(rp_val, sizeof rp_val);
}

static bool
rp_check(struct rrun *r)
{
   float s[3][2];
   for (unsigned i = 0; i < 3; i++)
      ndc_to_px(rp_pos[4 * i] / rp_pos[4 * i + 3], rp_pos[4 * i + 1] / rp_pos[4 * i + 3], s[i]);
   unsigned inside = 0;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         float b[3];
         const int where = tri_where(s, px, py, b);
         if (where == 0)
            continue;
         if (where < 0) {
            if (!rwant(r, 0, px, py, clear_col, 4, 0))
               return false;
            continue;
         }
         inside++;
         float num = 0, den = 0, lin = 0;
         for (unsigned i = 0; i < 3; i++) {
            num += b[i] * rp_val[i] / rp_pos[4 * i + 3];
            den += b[i] / rp_pos[4 * i + 3];
            lin += b[i] * rp_val[i];
         }
         const float want[4] = { num / den, lin, rp_val[0], 10 };
         if (!rwant(r, 0, px, py, want, 2, 2e-3f) || !rwant(r, 0, px, py, want, 4, 2e-3f))
            return false;
         if (rcol(r, 0, px, py)[2] != rp_val[0] || rcol(r, 0, px, py)[3] != 10) {
            snprintf(r->why, sizeof r->why, "pixel (%u,%u): flat %.7g and %.7g, want the first vertex's %.7g and 10", px, py,
                     rcol(r, 0, px, py)[2], rcol(r, 0, px, py)[3], rp_val[0]);
            return false;
         }
      }
   if (inside < 200) {
      snprintf(r->why, sizeof r->why, "only %u pixels inside the triangle", inside);
      return false;
   }
   return true;
}

/* ---- r_texture ---------------------------------------------------------------------------------------------------- */

static void
rt_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < sizeof r->tex; i++)
      r->tex[i] = (uint8_t)(rnd() >> 24);
   MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:16 height:16 mipmapped:NO];
   td.usage = MTLTextureUsageShaderRead;
   td.storageMode = MTLStorageModePrivate;
   r->ftex[0] = [dev newTextureWithDescriptor:td];
   r->tstage[0] = rbuf(r->tex, sizeof r->tex);
   r->tw[0] = r->th[0] = 16;
   r->tbpp[0] = 4;
   MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
   sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterNearest;
   sd.sAddressMode = sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
   sd.normalizedCoordinates = YES;
   r->fsamp[0] = [dev newSamplerStateWithDescriptor:sd];
   [sd release];
}

static float
rt_texel(const struct rrun *r, int x, int y, unsigned c)
{
   x = x < 0 ? 0 : x > 15 ? 15 : x;
   y = y < 0 ? 0 : y > 15 ? 15 : y;
   return r->tex[(y * 16 + x) * 4 + c] / 255.0f;
}

static bool
rt_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float u = px_u(px), w = px_w(py);
         float n[4], l[4];
         const float tx = u * 16 - 0.5f, ty = w * 16 - 0.5f;
         const int x0 = (int)floorf(tx), y0 = (int)floorf(ty);
         const float fx = tx - x0, fy = ty - y0;
         for (unsigned c = 0; c < 4; c++) {
            n[c] = rt_texel(r, (int)(u * 16), (int)(w * 16), c);
            l[c] = (1 - fy) * ((1 - fx) * rt_texel(r, x0, y0, c) + fx * rt_texel(r, x0 + 1, y0, c)) +
                   fy * ((1 - fx) * rt_texel(r, x0, y0 + 1, c) + fx * rt_texel(r, x0 + 1, y0 + 1, c));
         }
         if (!rwant(r, 0, px, py, n, 4, 1e-6f) || !rwant(r, 1, px, py, l, 4, 1.0f / 128))
            return false;
      }
   return true;
}

/* ---- r_argpixel (round 5) ---------------------------------------------------------------------------------------- */

static void
rap_setup(struct rrun *r)
{
   rt_setup(r);
   [r->fsamp[0] release];
   for (unsigned i = 0; i < 2; i++) {
      MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
      sd.minFilter = sd.magFilter = i ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
      sd.mipFilter = MTLSamplerMipFilterNotMipmapped;
      sd.sAddressMode = sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
      sd.normalizedCoordinates = NO;
      r->fsamp[i] = [dev newSamplerStateWithDescriptor:sd];
      [sd release];
   }
}

/* ---- r_fcout (round 5) -------------------------------------------------------------------------------------------- */

/* fco_tint true (its varying exists), fco_extra false (its does not), fco_target 0: the output is [[color(1)]] */
static const struct fcset fc_fcout = { 3, { { 0, 1, { 1 } }, { 1, 1, { 0 } }, { 2, 4, { 0 } } } };

static bool
rfo_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float want[4] = { px_u(px), px_w(py), 0.5f, 1 };
         if (!rwant(r, 0, px, py, clear_col, 4, 1e-6f) || !rwant(r, 1, px, py, want, 4, 1e-4f))
            return false;
      }
   return true;
}

/* ---- r_discard ---------------------------------------------------------------------------------------------------- */

static bool
rd_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const bool gone = ((px >> 2) ^ (py >> 2)) & 1;
         const float want[4] = { (px + 0.5f) / 64, (py + 0.5f) / 64, 0.5f, 1 };
         if (!rwant(r, 0, px, py, gone ? clear_col : want, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_depth ------------------------------------------------------------------------------------------------------ */

static bool
rz_check(struct rrun *r)
{
   const float *d = r->dback.contents;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float want[4] = { 0.5f, 1, 0, 1 };
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
         const float dz = (px + 0.5f + py + 0.5f) / 256.0f, got = d[py * RW + px];
         if (!(fabsf(got - dz) <= 1e-6f)) {
            snprintf(r->why, sizeof r->why, "depth at (%u,%u): %.7g, want %.7g", px, py, got, dz);
            return false;
         }
      }
   return true;
}

/* ---- r_nofrag (round 14) ------------------------------------------------------------------------------------------- */

/* no fragment function: the depth of the plane the vertex stage writes, z = (x + 1) / 4 + (y + 1) / 8 in NDC, at each
 * pixel's centre (the SPIR-V road's empty fragment module stands in on both roads) */
static bool
rnf_check(struct rrun *r)
{
   const float *d = r->dback.contents;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float x = (px + 0.5f) / RW * 2.0f - 1.0f, y = 1.0f - (py + 0.5f) / RH * 2.0f;
         const float want = (x + 1.0f) * 0.25f + (y + 1.0f) * 0.125f, got = d[py * RW + px];
         if (!(fabsf(got - want) <= 1e-5f)) {
            snprintf(r->why, sizeof r->why, "depth at (%u,%u): %.7g, want %.7g", px, py, got, want);
            return false;
         }
      }
   return true;
}

/* ---- r_mrt -------------------------------------------------------------------------------------------------------- */

static bool
rm_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float u = px_u(px), w = px_w(py);
         const uint8_t *g = (const uint8_t *)r->back[0].contents + ((size_t)py * RW + px) * 4;
         const float want[4] = { u, w, 0.25f, 1 };
         for (unsigned c = 0; c < 4; c++) {
            const int q = (int)lrintf(want[c] * 255);
            if (abs((int)g[c] - q) > 1) {
               snprintf(r->why, sizeof r->why, "rgba8 pixel (%u,%u) component %u: %u, want %d (1 LSB)", px, py, c, g[c], q);
               return false;
            }
         }
         const float f = ((const float *)r->back[1].contents)[py * RW + px], fw = u * 100 + w;
         if (!(fabsf(f - fw) <= 1e-4f * fw)) {
            snprintf(r->why, sizeof r->why, "r32float pixel (%u,%u): %.7g, want %.7g (1e-4 relative)", px, py, f, fw);
            return false;
         }
      }
   return true;
}

/* ---- r_front ------------------------------------------------------------------------------------------------------ */

static const float rf_tri[12] = { -0.9f, -0.9f, -0.5f, 0.9f, -0.1f, -0.9f,    /* clockwise on screen: front */
                                  0.1f, -0.9f, 0.9f, -0.9f, 0.5f, 0.9f };     /* counter-clockwise: back */

static void
rf_setup(struct rrun *r)
{
   r->vbuf[0] = rbuf(rf_tri, sizeof rf_tri);
}

static bool
rf_check(struct rrun *r)
{
   float s[2][3][2];
   for (unsigned t = 0; t < 2; t++)
      for (unsigned i = 0; i < 3; i++)
         ndc_to_px(rf_tri[6 * t + 2 * i], rf_tri[6 * t + 2 * i + 1], s[t][i]);
   static const float red[4] = { 1, 0, 0, 1 }, green[4] = { 0, 1, 0, 1 };
   unsigned seen[2] = { 0, 0 };
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         float b[3];
         const int w0 = tri_where(s[0], px, py, b), w1 = tri_where(s[1], px, py, b);
         const float *want = w0 > 0 ? red : w1 > 0 ? green : (w0 < 0 && w1 < 0) ? clear_col : NULL;
         if (!want)
            continue;
         if (w0 > 0 || w1 > 0)
            seen[w0 > 0 ? 0 : 1]++;
         if (!rwant(r, 0, px, py, want, 4, 0))
            return false;
      }
   if (seen[0] < 100 || seen[1] < 100) {
      snprintf(r->why, sizeof r->why, "too few pixels inside the triangles (%u, %u)", seen[0], seen[1]);
      return false;
   }
   return true;
}

/* ---- r_points ----------------------------------------------------------------------------------------------------- */

static const float rpt_px[8] = { 16, 16, 48, 16, 16, 48, 40, 44 };

static void
rpt_setup(struct rrun *r)
{
   float p[8];
   for (unsigned i = 0; i < 4; i++) {
      p[2 * i] = rpt_px[2 * i] / 32 - 1;
      p[2 * i + 1] = 1 - rpt_px[2 * i + 1] / 32;
   }
   r->vbuf[0] = rbuf(p, sizeof p);
}

static bool
rpt_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float *want = clear_col;
         float pc[4] = { 0, 0, 0, 1 };
         for (unsigned i = 0; i < 4; i++) {
            const float x0 = rpt_px[2 * i] - 4, y0 = rpt_px[2 * i + 1] - 4;
            if (px >= x0 && px < x0 + 8 && py >= y0 && py < y0 + 8) {
               pc[0] = (px + 0.5f - x0) / 8;
               pc[1] = (py + 0.5f - y0) / 8;
               want = pc;
            }
         }
         if (!rwant(r, 0, px, py, want, 4, 1e-5f))
            return false;
      }
   return true;
}

/* ---- r_fc --------------------------------------------------------------------------------------------------------- */

static const struct fcset fc_render = { 3, { { 0, 1, { 1 } }, { 1, 4, { 0x00, 0x00, 0x00, 0x3f } /* 0.5 */ }, { 2, 4, { 2 } } } };

static bool
rfc_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float want[4] = { 1, px_u(px) * 0.5f, 0, 1 };
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_amp (round 13) ---------------------------------------------------------------------------------------------- */

/* [[amplification_id]] 0 and [[amplification_count]] 1 in a pipeline that is not amplified: the quad unmoved, every
 * pixel (0.25, 0.5, 0.125, 0.75) */
/* r_amp_off (round 14): r_amp's pipeline made with maxVertexAmplificationCount 2 while the plugin does not amplify
 * (NVMTL_VERTEX_AMPLIFICATION unset: no multiview pass, the stages the ordinary ones on the SPIR-V road too): the count 1,
 * the id 0, and with the road on it takes the road */
static void
ramp2_pdesc(MTLRenderPipelineDescriptor *d)
{
   d.maxVertexAmplificationCount = 2;
}

static bool
ramp_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float want[4] = { 0.25f, 0.5f, 0.125f, 0.75f };
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}

/* r_amp_mv (round 19): r_ampmv's pipeline amplified into 2 views (NVMTL_VERTEX_AMPLIFICATION=1, multiview): view v's
 * quad moved right by v / 4 in clip space, so layer 1's first 8 columns keep the clear; every covered pixel
 * (v / 2 + 0.25, 1, 2 v, 1.5), exactly: [[amplification_id]] the view index in both stages, the count 2 */
static bool
rampmv_check(struct rrun *r)
{
   const float *f = (const float *)r->back[0].contents;
   for (unsigned l = 0; l < 2; l++)
      for (unsigned py = 0; py < RH; py++)
         for (unsigned px = 0; px < RW; px++) {
            const float *g = f + ((size_t)l * RW * RH + (size_t)py * RW + px) * 4;
            const bool covered = !(l == 1 && px < RW / 8);
            const float want[4] = { covered ? l * 0.5f + 0.25f : clear_col[0], covered ? 1.0f : clear_col[1],
                                    covered ? l * 2.0f : clear_col[2], covered ? 1.5f : clear_col[3] };
            if (memcmp(g, want, sizeof want))
               return snprintf(r->why, sizeof r->why, "layer %u pixel (%u,%u): %g %g %g %g, want %g %g %g %g (exact)", l, px, py,
                               g[0], g[1], g[2], g[3], want[0], want[1], want[2], want[3]), false;
         }
   return true;
}

/* r_amp_frac (round 21): r_ampf's pipeline amplified into 2 views: every pixel of layer v (v + 0.125, v + 0.25,
 * v / 2 + 0.375, 0.75 v - 0.0625), exactly: the fragment's adds of a constant with a fraction to the view index it reads
 * and to the vertex stage's, interpolated and flat */
static bool
rampf_check(struct rrun *r)
{
   const float *f = (const float *)r->back[0].contents;
   for (unsigned l = 0; l < 2; l++)
      for (unsigned py = 0; py < RH; py++)
         for (unsigned px = 0; px < RW; px++) {
            const float *g = f + ((size_t)l * RW * RH + (size_t)py * RW + px) * 4;
            const float want[4] = { l + 0.125f, l + 0.25f, l * 0.5f + 0.375f, l * 0.75f - 0.0625f };
            if (memcmp(g, want, sizeof want))
               return snprintf(r->why, sizeof r->why, "layer %u pixel (%u,%u): %g %g %g %g, want %g %g %g %g (exact)", l, px, py,
                               g[0], g[1], g[2], g[3], want[0], want[1], want[2], want[3]), false;
         }
   return true;
}

/* ---- r_gluni (round 13) -------------------------------------------------------------------------------------------- */

/* a GL program's uniform buffers: the vertex stage's at buffer(1) (scale and offset in word 0..3, the colour in 8..11),
 * the fragment stage's at buffer(0) (a factor in 4..7, an addend in 12..15), each holding the bytes the variant reads.
 * With NVMTL_UNIFORM_CBUF=0 no variant is made and both roads read them through the table */
static void
rgu_setup(struct rrun *r)
{
   setup_quad(r);
   const float vu[12] = { 1, 1, 0, 0, 9, 9, 9, 9, 0.25f, 0.5f, 0.75f, 1.0f };
   r->vbuf[1] = rbuf(vu, sizeof vu);
   const float fu[16] = { 7, 7, 7, 7, 0.5f, 0.5f, 0.5f, 0.5f, 7, 7, 7, 7, 0.125f, 0, 0.25f, 0 };
   r->fbuf[0] = rbuf(fu, sizeof fu);
}

static bool
rgu_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float want[4] = { 0.25f, 0.25f, 0.625f, 0.5f };
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_vpidx (round 13) -------------------------------------------------------------------------------------------- */

/* [[viewport_array_index]] read by the fragment: 0 (one viewport), every pixel (0.25, x / 64, 0.5, 1) */
static bool
rvp_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float want[4] = { 0.25f, (px + 0.5f) / 64.0f, 0.5f, 1.0f };
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_a8 (round 13) ----------------------------------------------------------------------------------------------- */

/* an A8Unorm attachment (0) holds the output's alpha, floor(x) / 64 at unorm8, and the float one (1) is as written */
static bool
ra8_check(struct rrun *r)
{
   const uint8_t *a = r->back[0].contents;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float x = (float)px / 64.0f;
         const unsigned want = (unsigned)lrintf((float)(__fp16)x * 255.0f), got = a[py * RW + px];
         if (got > want + 1 || got + 1 < want) {
            snprintf(r->why, sizeof r->why, "A8 (%u, %u) = %u, expected %u", px, py, got, want);
            return false;
         }
         const float want1[4] = { 0.25f, x, 0.75f, 0.5f };
         if (!rwant(r, 1, px, py, want1, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_stencil (round 13) ------------------------------------------------------------------------------------------ */

/* a fragment's [[stencil]] export: every pixel's stencil the value it exported, (7 x + 13 y) & 0xff, on both roads (the
 * translator lowers the export to a per-bit discard and the plugin replays the draw per bit; the road does the same) */
static bool
rst_check(struct rrun *r)
{
   const uint8_t *s = r->sback.contents;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const unsigned want = (px * 7u + py * 13u) & 0xffu, got = s[py * RW + px];
         if (got != want) {
            snprintf(r->why, sizeof r->why, "stencil (%u, %u) = %u, expected %u", px, py, got, want);
            return false;
         }
      }
   const float want[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
   return rwant(r, 0, 3, 5, want, 4, 1e-6f);
}

/* ---- r_buffers ---------------------------------------------------------------------------------------------------- */

static void
rb_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 16; i++)
      for (unsigned c = 0; c < 4; c++)
         r->pal[i][c] = rndf(0, 1);
   for (unsigned i = 0; i < 1000; i++)
      r->idx[i] = rnd();
   const uint32_t n = 1000;
   r->fbuf[0] = rbuf(r->pal, sizeof r->pal);
   r->fbuf[3] = rbuf(r->idx, sizeof r->idx);
   r->fbuf[5] = rbuf(&n, sizeof n);
}

static bool
rb_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++)
         if (!rwant(r, 0, px, py, r->pal[r->idx[(py * 64 + px) % 1000] & 15], 4, 0))
            return false;
   return true;
}

/* ---- r_clip ------------------------------------------------------------------------------------------------------- */

static bool
rc_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float x = (px + 0.5f) / 32 - 1;   /* NDC; clipped where x < 0.25 */
         if (fabsf(x - 0.25f) < 1.5f / 32)
            continue;
         const float want[4] = { px_u(px), px_v(py), 0.75f, 1 };
         if (!rwant(r, 0, px, py, x > 0.25f ? want : clear_col, 4, 1e-4f))
            return false;
      }
   return true;
}

/* ---- r_primid ----------------------------------------------------------------------------------------------------- */

static bool
rq_check(struct rrun *r)
{
   /* the quad's first triangle is (-1,-1) (1,-1) (-1,1): in pixels (y down) the half below the diagonal from the top
    * left to the bottom right, where y > x */
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float d = (px + 0.5f) - (py + 0.5f);   /* > 0: the second triangle */
         if (fabsf(d) < 2.5f)
            continue;
         const float want[4] = { d < 0 ? 0.0f : 1.0f, 1, 0, 1 };
         if (!rwant(r, 0, px, py, want, 4, 0))
            return false;
      }
   return true;
}

/* ---- r_fckept (round 14) ------------------------------------------------------------------------------------------ */

/* a palette of RFCK_PAL floats indexed by data (idx[p] = p % 80): past its end 0, on both roads (the translator's module
 * keeps it a bounds-checked descriptor; the road reads it through the same descriptor after the kept-buffer retry) */
#define RFCK_PAL 64u
static const struct fcset fc_fckept_a = { 1, { { 0, 4, { 0x00, 0x00, 0x00, 0x40 } } } };   /* fck_scale 2.0 */
static const struct fcset fc_fckept_b = { 1, { { 0, 4, { 0x00, 0x00, 0x00, 0x3f } } } };   /* fck_scale 0.5 */
static float rfck_pal(uint32_t i) { return (float)(i * 3u + 1u) * 0.25f; }

static void
rfck_setup(struct rrun *r)
{
   setup_quad(r);
   uint32_t idx[RW * RH];
   for (uint32_t p = 0; p < RW * RH; p++)
      idx[p] = p % 80u;
   r->fbuf[0] = rbuf(idx, sizeof idx);
   float pal[RFCK_PAL];
   for (uint32_t i = 0; i < RFCK_PAL; i++)
      pal[i] = rfck_pal(i);
   r->fbuf[1] = rbuf(pal, sizeof pal);
}

static bool
rfck_check_scale(struct rrun *r, float scale)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const uint32_t k = (py * RW + px) % 80u;
         const float want[4] = { k < RFCK_PAL ? rfck_pal(k) * scale : 0.0f, (float)k, scale, 1 };
         if (!rwant(r, 0, px, py, want, 4, 0))
            return false;
      }
   return true;
}
static bool rfck_check_a(struct rrun *r) { return rfck_check_scale(r, 2.0f); }
static bool rfck_check_b(struct rrun *r) { return rfck_check_scale(r, 0.5f); }

/* ---- r_fcin ------------------------------------------------------------------------------------------------------- */

/* the constants: fci_col true, fci_junk false (its attribute and its varying do not exist) */
static const struct fcset fc_fcin = { 2, { { 0, 1, { 1 } }, { 1, 1, { 0 } } } };
/* r_fcin_missing: fci_col not given at all. The translator reads a constant left out as 0 (the input and the output it
 * guards do not exist); since round 12 the frontend does too (the request carries every constant the function was made
 * with, the same set the translator specializes), so it takes the road */
static const struct fcset fc_fcin_missing = { 1, { { 1, 1, { 0 } } } };
/* r_fcopt, r_fcopt_gen (round 12): fco_count is never given (CoreAnimation's optional constants), fco_gen false or true */
static const struct fcset fc_fcopt = { 1, { { 0, 1, { 0 } } } };
static const struct fcset fc_fcopt_gen = { 1, { { 0, 1, { 1 } } } };

static bool
rfop_check(struct rrun *r)
{
   /* fco_count reads 0, is_function_constant_defined false (fco_n 5), fco_has_col false: no tint */
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float want[4] = { px_u(px), px_v(py), 0.625f, 0 };
         if (!rwant(r, 0, px, py, want, 4, 1e-4f))
            return false;
      }
   return true;
}

static void
rfi_vdesc(MTLVertexDescriptor *vd)
{
   vd.attributes[0].format = MTLVertexFormatFloat2;
   vd.attributes[0].offset = 0;
   vd.attributes[0].bufferIndex = 2;
   vd.attributes[1].format = MTLVertexFormatFloat4;
   vd.attributes[1].offset = 8;
   vd.attributes[1].bufferIndex = 2;
   vd.layouts[2].stride = 24;
   vd.layouts[2].stepFunction = MTLVertexStepFunctionPerVertex;
}

static void
rfi_setup(struct rrun *r)
{
   float v[6][6];
   for (unsigned i = 0; i < 6; i++) {
      const float u = quad[2 * i] * 0.5f + 0.5f, w = quad[2 * i + 1] * 0.5f + 0.5f;
      const float row[6] = { quad[2 * i], quad[2 * i + 1], u, w, 0.25f, 1 };
      memcpy(v[i], row, sizeof row);
   }
   r->vbuf[2] = rbuf(v, sizeof v);
}

static bool
rfi_missing_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float want[4] = { px_u(px), px_v(py), 0, 0 };
         if (!rwant(r, 0, px, py, want, 4, 1e-4f))
            return false;
      }
   return true;
}

static bool
rfi_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float want[4] = { px_u(px), px_v(py), 0.5f, 1 };
         if (!rwant(r, 0, px, py, want, 4, 1e-4f))
            return false;
      }
   return true;
}

/* ---- r_rleblit ---------------------------------------------------------------------------------------------------- */

/* CoreAnimation's buffer-to-image blit (Terminal's window): three rects, each a strip of 4 vertices of its own instance,
 * whose pixels are bytes of a 1.2 MB buffer at offset + x + y * bpr (the last rect's offset far into it) */
struct rbl_rect { float min[2], size[2], offset, bpr; };
static const struct rbl_rect rbl_rects[3] = {
   { { 4, 60 }, { 20, 24 }, 1234, 37 },
   { { 30, 60 }, { 30, 10 }, 40000, 64 },
   { { 8, 30 }, { 50, 26 }, 1100003, 61 },
};
#define RBL_BYTES (1200u * 1024u)

static uint8_t rbl_byte(unsigned i) { return (uint8_t)((i * 2654435761u) >> 13); }

static void
rbl_setup(struct rrun *r)
{
   const float mvp[16] = { 1.0f / 32, 0, 0, 0, 0, 1.0f / 32, 0, 0, 0, 0, 1, 0, -1, -1, 0, 1 };   /* columns */
   const float color[4] = { 1.0f / 255, 0.5f / 255, 0.25f / 255, 1.0f / 255 };
   r->vbuf[1] = rbuf(rbl_rects, sizeof rbl_rects);
   r->vbuf[2] = rbuf(mvp, sizeof mvp);
   r->fbuf[1] = rbuf(color, sizeof color);
   r->fbuf[9] = rbuf(NULL, RBL_BYTES);
   uint8_t *b = r->fbuf[9].contents;
   for (unsigned i = 0; i < RBL_BYTES; i++)
      b[i] = rbl_byte(i);
}

/* the same data in managed buffers, as CoreAnimation keeps them on a Mac with a discrete GPU */
static id<MTLBuffer>
rbuf_managed(const void *data, size_t n)
{
   id<MTLBuffer> b = [dev newBufferWithLength:n options:MTLResourceStorageModeManaged];
   if (!b) {
      fprintf(stderr, "plugin_run: newBufferWithLength:%zu (managed) failed\n", n);
      exit(2);
   }
   memcpy(b.contents, data, n);
   [b didModifyRange:NSMakeRange(0, n)];
   return b;
}

static void
rbl_setup_managed(struct rrun *r)
{
   rbl_setup(r);
   id<MTLBuffer> *slots[4] = { &r->vbuf[1], &r->vbuf[2], &r->fbuf[1], &r->fbuf[9] };
   for (unsigned i = 0; i < 4; i++) {
      id<MTLBuffer> m = rbuf_managed((*slots[i]).contents, (*slots[i]).length);
      [*slots[i] release];
      *slots[i] = m;
   }
}

/* both targets: a rect's pixel is its byte times the colour (BGRA8, 1 LSB), any other the clear colour */
static bool
rbl_check(struct rrun *r)
{
   for (unsigned att = 0; att < 2; att++)
      for (unsigned py = 0; py < RH; py++)
         for (unsigned px = 0; px < RW; px++) {
            float want[4] = { clear_col[0], clear_col[1], clear_col[2], clear_col[3] };
            for (unsigned k = 0; k < 3; k++) {
               const struct rbl_rect *q = &rbl_rects[k];
               const int x = (int)px - (int)q->min[0], y = (int)py - (64 - (int)q->min[1]);
               if (x < 0 || y < 0 || x >= (int)q->size[0] || y >= (int)q->size[1])
                  continue;
               const float v = rbl_byte((unsigned)(q->offset + x + y * q->bpr)) / 255.0f;
               want[0] = v; want[1] = v * 0.5f; want[2] = v * 0.25f; want[3] = v;
            }
            const uint8_t *g = (const uint8_t *)r->back[att].contents + ((size_t)py * RW + px) * 4;
            const float bgra[4] = { want[2], want[1], want[0], want[3] };
            for (unsigned c = 0; c < 4; c++) {
               const int q = (int)lrintf(bgra[c] * 255);
               if (abs((int)g[c] - q) > 1) {
                  snprintf(r->why, sizeof r->why, "attachment %u bgra8 pixel (%u,%u) byte %u: %u, want %d (1 LSB)", att, px, py,
                           c, g[c], q);
                  return false;
               }
            }
         }
   return true;
}

/* the same blit into one R8 target (CoreAnimation's 576x576 glyph and mask atlas in Terminal): the fragment's color(1)
 * has no attachment */
static bool
rbl8_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         float want = clear_col[0];
         for (unsigned k = 0; k < 3; k++) {
            const struct rbl_rect *q = &rbl_rects[k];
            const int x = (int)px - (int)q->min[0], y = (int)py - (64 - (int)q->min[1]);
            if (x >= 0 && y >= 0 && x < (int)q->size[0] && y < (int)q->size[1])
               want = rbl_byte((unsigned)(q->offset + x + y * q->bpr)) / 255.0f;
         }
         const uint8_t g = ((const uint8_t *)r->back[0].contents)[(size_t)py * RW + px];
         const int q = (int)lrintf(want * 255);
         if (abs((int)g - q) > 1) {
            snprintf(r->why, sizeof r->why, "r8 pixel (%u,%u): %u, want %d (1 LSB)", px, py, g, q);
            return false;
         }
      }
   return true;
}

/* the blit with a NaN offset in its third rect: Metal converts the NaN index to 0, so that rect shows byte 0. The road
 * before 3.0.24 converted it to 0x80000000, a read 2 GiB below the buffer: the MMU fault (Xid 31) Terminal hit */
static const struct rbl_rect rbl_nan_rects[3] = {
   { { 4, 60 }, { 20, 24 }, 1234, 37 },
   { { 30, 60 }, { 30, 10 }, 40000, 64 },
   { { 8, 30 }, { 50, 26 }, NAN, 61 },
};

static void
rbl_nan_setup(struct rrun *r)
{
   rbl_setup(r);
   [r->vbuf[1] release];
   r->vbuf[1] = rbuf(rbl_nan_rects, sizeof rbl_nan_rects);
}

static bool
rbl_nan_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         float want = clear_col[0];
         for (unsigned k = 0; k < 3; k++) {
            const struct rbl_rect *q = &rbl_nan_rects[k];
            const int x = (int)px - (int)q->min[0], y = (int)py - (64 - (int)q->min[1]);
            if (x >= 0 && y >= 0 && x < (int)q->size[0] && y < (int)q->size[1])
               want = rbl_byte(q->offset != q->offset ? 0u : (unsigned)(q->offset + x + y * q->bpr)) / 255.0f;
         }
         const uint8_t g = ((const uint8_t *)r->back[0].contents)[(size_t)py * RW + px];
         const int q = (int)lrintf(want * 255);
         if (abs((int)g - q) > 1) {
            snprintf(r->why, sizeof r->why, "r8 pixel (%u,%u): %u, want %d (1 LSB; a NaN index reads byte 0)", px, py, g, q);
            return false;
         }
      }
   return true;
}

/* the blit with its first rect at the start of a buffer whose rows are 256 MB apart, its top-left corner at an odd pixel:
 * the helper lanes of the quads along its top edge (uv.y extrapolated to -0.5, so y = -1) read 256 MB before the buffer.
 * The SPIR-V road's module returns its helper invocations at the entry (the plugin's nvmtl_independent_helpers.h); the
 * road's did not before 3.0.26, and the read before a glyph at the start of its buffer was Terminal's GPU fault */
#define RBH_BPR (256u << 20)
static const struct rbl_rect rbh_rects[2] = {
   { { 5, 41 }, { 5, 2 }, 0, (float)RBH_BPR },
   { { 21, 13 }, { 7, 3 }, 64, 9 },
};

static void
rbh_setup(struct rrun *r)
{
   const float mvp[16] = { 1.0f / 32, 0, 0, 0, 0, 1.0f / 32, 0, 0, 0, 0, 1, 0, -1, -1, 0, 1 };
   const float color[4] = { 1.0f / 255, 0.5f / 255, 0.25f / 255, 1.0f / 255 };
   r->vbuf[1] = rbuf(rbh_rects, sizeof rbh_rects);
   r->vbuf[2] = rbuf(mvp, sizeof mvp);
   r->fbuf[1] = rbuf(color, sizeof color);
   r->fbuf[9] = rbuf(NULL, RBH_BPR + 64);
   uint8_t *b = r->fbuf[9].contents;
   for (unsigned i = 0; i < 128; i++)
      b[i] = rbl_byte(i);
   for (unsigned i = 0; i < 64; i++)
      b[RBH_BPR + i] = rbl_byte(RBH_BPR + i);
}

static bool
rbh_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         float want = clear_col[0];
         for (unsigned k = 0; k < 2; k++) {
            const struct rbl_rect *q = &rbh_rects[k];
            const int x = (int)px - (int)q->min[0], y = (int)py - (64 - (int)q->min[1]);
            if (x >= 0 && y >= 0 && x < (int)q->size[0] && y < (int)q->size[1])
               want = rbl_byte((unsigned)(q->offset + x + y * q->bpr)) / 255.0f;
         }
         const uint8_t g = ((const uint8_t *)r->back[0].contents)[(size_t)py * RW + px];
         const int q = (int)lrintf(want * 255);
         if (abs((int)g - q) > 1) {
            snprintf(r->why, sizeof r->why, "r8 pixel (%u,%u): %u, want %d (1 LSB)", px, py, g, q);
            return false;
         }
      }
   return true;
}

/* ---- r_oob: a buffer read at an index the data gives, some past its end -------------------------------------------- */

#define ROB_PAL 16u
static void
rob_setup(struct rrun *r)
{
   setup_quad(r);
   float pal[ROB_PAL][4];
   for (unsigned i = 0; i < ROB_PAL; i++)
      for (unsigned c = 0; c < 4; c++)
         pal[i][c] = (i + 1) * 0.0625f - c * 0.01f;
   r->fbuf[0] = rbuf(pal, sizeof pal);
   uint32_t idx[RW * RH];
   for (unsigned i = 0; i < RW * RH; i++)
      idx[i] = (i % 7) == 3 ? ROB_PAL + 256 + i % 100 : i % ROB_PAL;   /* every 7th pixel 4 KB and more past the end */
   for (unsigned i = 5; i < RW * RH; i += 11)   /* byte offsets past 4 GiB: 32-bit, as the SPIR-V road's (k * 16 wraps) */
      idx[i] = 0x10000000u * (1 + i % 15) + i % (ROB_PAL + 4);
   r->fbuf[3] = rbuf(idx, sizeof idx);
}

/* the palette entry index k reads, or -1 for 0: in range, past the end, or past 4 GiB with the 32-bit byte offset the
 * SPIR-V road's descriptor access computes */
static int
rob_entry(uint32_t k)
{
   const uint32_t at = k * 16u;   /* mod 2^32 */
   return at / 16u < ROB_PAL ? (int)(at / 16u) : -1;
}

/* in range: the palette entry; past the end: 0, as the SPIR-V road's bounds-checked descriptor reads it */
static bool
rob_check(struct rrun *r)
{
   const uint32_t *idx = r->fbuf[3].contents;
   const float *pal = r->fbuf[0].contents;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const int e = rob_entry(idx[py * RW + px]);
         const float zero[4] = { 0, 0, 0, 0 };
         if (!rwant(r, 0, px, py, e >= 0 ? pal + e * 4 : zero, 4, 0))
            return false;
      }
   return true;
}

/* ---- r_oob2: a vertex function's buffer past its end, 8- and 16-bit elements at a buffer's tail ------------------- */

#define ROB2_B8 13u   /* bytes: 13 to 15 lie in the 4-byte rounding of the descriptor's range */
#define ROB2_H 5u     /* halves (10 bytes): half 5 lies in the rounding */
static const float rob2_quad[12] = { -1, -1, 1, -1, -1, 1, 1, -1, 1, 1, -1, 1 };

static void
rob2_setup(struct rrun *r)
{
   r->vbuf[0] = rbuf(rob2_quad, sizeof rob2_quad);
   float vpal[8][4];
   for (unsigned i = 0; i < 8; i++)
      for (unsigned c = 0; c < 4; c++)
         vpal[i][c] = (float)(i * 4 + c) * 0.125f;
   r->vbuf[1] = rbuf(vpal, sizeof vpal);
   const uint32_t vidx[6] = { 5, 5, 5, 1000, 1000, 1000 };   /* the first triangle in range, the second past the end */
   r->vbuf[2] = rbuf(vidx, sizeof vidx);
   float pal[ROB_PAL][4];
   for (unsigned i = 0; i < ROB_PAL; i++)
      for (unsigned c = 0; c < 4; c++)
         pal[i][c] = (i + 1) * 0.0625f - c * 0.01f;
   r->fbuf[0] = rbuf(pal, sizeof pal);
   uint32_t idx[2 * RW * RH];
   for (unsigned i = 0; i < RW * RH; i++) {
      idx[i] = (i % 5) == 2 ? 0x10000000u * (1 + i % 15) + i % (ROB_PAL + 4) : (i % 9) == 4 ? ROB_PAL + i % 300 : i % ROB_PAL;
      idx[RW * RH + i] = (i * 7u) % 23u;   /* 0 to 22: past both buffers' ends from 16 and 6 on (the pixel
                                           * PLUGIN_RUN_CORRUPT changes reads a known one) */
   }
   r->fbuf[3] = rbuf(idx, sizeof idx);
   uint8_t b8[ROB2_B8];
   for (unsigned i = 0; i < ROB2_B8; i++)
      b8[i] = (uint8_t)(17 + 9 * i);
   r->fbuf[4] = rbuf(b8, sizeof b8);
   uint16_t h[ROB2_H];
   for (unsigned i = 0; i < ROB2_H; i++)
      h[i] = f2h(1.5f + (float)i * 0.25f);
   r->fbuf[5] = rbuf(h, sizeof h);
}

static bool
rob2_check(struct rrun *r)
{
   const float *vpal = r->vbuf[1].contents, *pal = r->fbuf[0].contents;
   const uint32_t *idx = r->fbuf[3].contents;
   const uint8_t *b8 = r->fbuf[4].contents;
   const uint16_t *h = r->fbuf[5].contents;
   unsigned checked = 0;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         /* the first triangle is where u < w (x + y < 0 in NDC); the diagonal is not compared */
         if (px + 2 > py && py + 2 > px)
            continue;
         const bool first = px < py;
         const unsigned i = py * RW + px;
         const int e = rob_entry(idx[i]);
         const unsigned k = idx[RW * RH + i];
         float want[4];
         for (unsigned c = 0; c < 4; c++)
            want[c] = first ? vpal[5 * 4 + c] : 0.0f;
         /* within the rounding the bytes past the buffer's length are read as they are: not compared */
         const bool b8_known = k < ROB2_B8 || k >= ((ROB2_B8 + 3) & ~3u), h_known = k < ROB2_H || k * 2 >= ((ROB2_H * 2 + 3) & ~3u);
         /* (round 14: a lane not compared takes what was read, bit for bit: memory there may read as a NaN, which
          * the difference turned into a NaN expected value that no read equals) */
         want[0] = k < ROB2_B8 ? want[0] + (float)b8[k] : b8_known ? want[0] : rcol(r, 0, px, py)[0];
         want[1] = k < ROB2_H ? want[1] + h2f(h[k]) : h_known ? want[1] : rcol(r, 0, px, py)[1];
         want[2] += e >= 0 ? pal[e * 4 + 1] : 0.0f;
         want[3] += e >= 0 ? pal[e * 4 + 3] : 0.0f;
         if (!rwant(r, 0, px, py, want, 4, 0))
            return false;
         checked++;
      }
   if (checked < 3000)
      return snprintf(r->why, sizeof r->why, "only %u pixels compared", checked), false;
   return true;
}

/* ---- r_bsearch: a binary search through pointers into a bounds-checked buffer ---------------------------------------- */

#define RBS_N 37u
static void
rbs_setup(struct rrun *r)
{
   setup_quad(r);
   float sorted[RBS_N];
   for (unsigned i = 0; i < RBS_N; i++)
      sorted[i] = (float)i * 1.5f + 0.25f;
   r->fbuf[0] = rbuf(sorted, sizeof sorted);
   const uint32_t n = RBS_N;
   r->fbuf[1] = rbuf(&n, sizeof n);
   float keys[RW * RH];
   for (unsigned i = 0; i < RW * RH; i++)
      keys[i] = (float)(rnd() % 1300) * 0.05f - 2.0f;   /* -2 to 63: past the last element (54.25) for some */
   r->fbuf[2] = rbuf(keys, sizeof keys);
}

static bool
rbs_check(struct rrun *r)
{
   const float *sorted = r->fbuf[0].contents, *keys = r->fbuf[2].contents;
   unsigned past = 0;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float key = keys[py * RW + px];
         unsigned first = 0;
         while (first < RBS_N && !(key < sorted[first]))
            first++;   /* the upper bound */
         const float v = first < RBS_N ? sorted[first] : 0.0f;
         past += first == RBS_N;
         const float want[4] = { v, v * 2.0f, 0, 1 };
         if (!rwant(r, 0, px, py, want, 4, 0))
            return false;
      }
   if (!past)
      return snprintf(r->why, sizeof r->why, "no key past the last element"), false;
   return true;
}

/* ---- r_pixfrag: pixel-coordinate samples in a fragment function --------------------------------------------------- */

#define RPF_N 12u
static float rpf_tex[RPF_N * RPF_N];

static void
rpf_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < RPF_N * RPF_N; i++)
      rpf_tex[i] = (float)((int)(rnd() % 801) - 400) * 0.01f;
   MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR32Float width:RPF_N height:RPF_N mipmapped:NO];
   td.usage = MTLTextureUsageShaderRead;
   td.storageMode = MTLStorageModePrivate;
   r->ftex[0] = [dev newTextureWithDescriptor:td];
   r->tstage[0] = rbuf(rpf_tex, sizeof rpf_tex);
   r->tw[0] = r->th[0] = RPF_N;
   r->tbpp[0] = 4;
}

/* the translator's linear emulation of a 2D pixel-coordinate sample (airrun_tests.h pxm_linear, for this texture) */
static float
rpf_linear(float cx, float cy, int ox, int oy, bool zero)
{
   const float c[2] = { cx, cy };
   const int off[2] = { ox, oy };
   int base[2];
   float w[2][2];
   for (unsigned i = 0; i < 2; i++) {
      const float f = fminf(fmaxf(c[i], -9.0f), (float)RPF_N + 9.0f), biased = f - 0.5f, fl = floorf(biased);
      base[i] = (int)fl + off[i];
      w[i][0] = 1.0f - (biased - fl);
      w[i][1] = biased - fl;
   }
   float acc = 0;
   for (unsigned tap = 0; tap < 4; tap++) {
      int x = base[0] + (int)(tap & 1), y = base[1] + (int)(tap >> 1);
      const bool in = x >= 0 && x < (int)RPF_N && y >= 0 && y < (int)RPF_N;
      x = x < 0 ? 0 : x >= (int)RPF_N ? (int)RPF_N - 1 : x;
      y = y < 0 ? 0 : y >= (int)RPF_N ? (int)RPF_N - 1 : y;
      const float v = zero && !in ? 0.0f : rpf_tex[y * RPF_N + x];
      const float weight = w[0][tap & 1] * w[1][tap >> 1];
      acc += weight == 0.0f ? 0.0f : v * weight;
   }
   return acc;
}

static bool
rpf_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float cx = (float)px * 0.25f - 1.5f, cy = (float)py * 0.25f - 1.5f;
         const float want[4] = { rpf_linear(cx, cy, 0, 0, false), rpf_linear(cx, cy, 0, 0, true), rpf_linear(cx, cy, 0, 0, false),
                                 rpf_linear(cx + 0.25f, cy + 0.25f, 1, -1, true) };
         const float *got = rcol(r, 0, px, py);
         static const float tol[4] = { 2e-6f, 2e-6f, 0.035f, 2e-6f };   /* the hardware filter's 8-bit weights for [2] */
         for (unsigned c = 0; c < 4; c++)
            if (!(fabsf(got[c] - want[c]) <= tol[c]))
               return snprintf(r->why, sizeof r->why, "pixel (%u,%u) component %u: %.7g, want %.7g (tolerance %g)", px, py, c,
                               got[c], want[c], tol[c]), false;
      }
   return true;
}

/* ---- r_fetch, r_fetch_mrt, r_fetch_noatt: framebuffer fetch -------------------------------------------------------- */

/* With NVMTL_NO_FBFETCH=1 (WindowServer's default) the plugin reads [[color(n)]] directly (3.0.49: the pass's own
 * attachment as a sampled image behind a barrier, small draws split one triangle at a time), on either road: the
 * references then read what fetch on reads. With NVMTL_FETCH_DIRECT=0 too (3.0.48) it binds the zeroed dummy image for
 * every read: the references read zeros. With NVMTL_FETCH_COPY=1 the reads see copies of the attachments made before
 * the draw: what the draw's earlier instances wrote is not seen. */
static int
rfetch_mode(void)   /* 0 fetch (fetch on, or read directly with fetch off), 1 zeros, 2 copies */
{
   const char *e = getenv("NVMTL_NO_FBFETCH"), *c = getenv("NVMTL_FETCH_COPY"), *d = getenv("NVMTL_FETCH_DIRECT");
   return !(e && e[0] == '1') ? 0 : c && c[0] == '1' ? 2 : d && d[0] == '0' ? 1 : 0;
}
static bool rfetch_off(void) { return rfetch_mode() == 1; }

static float
q8(float x)
{
   return (float)lrintf(fminf(fmaxf(x, 0.0f), 1.0f) * 255.0f) / 255.0f;
}

static bool
rff_check(struct rrun *r)
{
   const bool off = rfetch_off(), copies = rfetch_mode() == 2;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float src0[4] = { px_u(px), px_w(py), 0.25f, 1 }, src1[4] = { px_u(px), px_w(py), 0.75f, 1 };
         float want[4];
         for (unsigned c = 0; c < 4; c++) {
            const float c1 = (off ? 0.0f : clear_col[c]) * 0.5f + src0[c] * 0.5f;
            want[c] = (off ? 0.0f : copies ? clear_col[c] : c1) * 0.5f + src1[c] * 0.5f;
         }
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}

static bool
rfm_check(struct rrun *r)
{
   const bool off = rfetch_off(), copies = rfetch_mode() == 2;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float u = px_u(px), w = px_w(py);
         const float src0[4] = { u, w, 0.25f, 1 }, src1[4] = { u, w, 0.75f, 1 };
         float d[4], c0[4];
         for (unsigned c = 0; c < 4; c++)
            d[c] = off ? 0.0f : q8(clear_col[c]);
         static const unsigned sw[4] = { 2, 1, 0, 3 };   /* .bgra */
         for (unsigned c = 0; c < 4; c++)
            c0[c] = q8(d[sw[c]] * 0.5f + src0[c] * 0.5f);
         for (unsigned c = 0; c < 4; c++)
            d[c] = off ? 0.0f : copies ? q8(clear_col[c]) : c0[c];
         const uint8_t *g = (const uint8_t *)r->back[0].contents + ((size_t)py * RW + px) * 4;
         for (unsigned c = 0; c < 4; c++) {
            const int want = (int)lrintf((d[sw[c]] * 0.5f + src1[c] * 0.5f) * 255.0f);
            if (abs((int)g[c] - want) > 2) {
               snprintf(r->why, sizeof r->why, "rgba8 pixel (%u,%u) component %u: %u, want %d (2 LSB)", px, py, c, g[c], want);
               return false;
            }
         }
         const float f = ((const float *)r->back[1].contents)[py * RW + px];
         const float f0 = (off ? 0.0f : clear_col[0]) * 2 + u, fw = (off ? 0.0f : copies ? clear_col[0] : f0) * 2 + u;
         if (!(fabsf(f - fw) <= 1e-5f * fmaxf(fw, 1.0f))) {
            snprintf(r->why, sizeof r->why, "r32float pixel (%u,%u): %.7g, want %.7g (1e-5 relative)", px, py, f, fw);
            return false;
         }
         const uint32_t k = ((const uint32_t *)r->back[2].contents)[py * RW + px], kw = off ? 1u : (px + 7u) * 3u + 1u;
         if (k != kw && !copies) {   /* the copies' first value is the integer clear, which the reference does not model */
            snprintf(r->why, sizeof r->why, "r32uint pixel (%u,%u): %u, want %u", px, py, k, kw);
            return false;
         }
      }
   return true;
}

static bool
rfn_check(struct rrun *r)
{
   const bool off = rfetch_off();
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float src[4] = { px_u(px), px_w(py), 0.5f, 1 };
         float want[4];
         for (unsigned c = 0; c < 4; c++)
            want[c] = (off ? 0.0f : clear_col[c]) * 0.5f + src[c] * 0.5f;
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_spos (round 19): programmable sample positions ------------------------------------------------------------- */

static const MTLSamplePosition rsp_pos[4] = { { 0.25f, 0.25f }, { 0.75f, 0.25f }, { 0.25f, 0.75f }, { 0.8125f, 0.6875f } };

static void
rsp_setup(struct rrun *r)
{
   setup_quad(r);
   const uint32_t k = 2;
   r->fbuf[0] = rbuf(&k, sizeof k);
}

/* every pixel: positions 0 and 1, 2 (by a buffer's index) and 11 (past the payload: 0), exactly */
static bool
rsp_check(struct rrun *r)
{
   const float a[4] = { rsp_pos[0].x, rsp_pos[0].y, rsp_pos[1].x, rsp_pos[1].y }, b[4] = { rsp_pos[2].x, rsp_pos[2].y, 0, 0 };
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++)
         if (!rwant(r, 0, px, py, a, 4, 0) || !rwant(r, 1, px, py, b, 4, 0))
            return false;
   return true;
}

/* ---- r_k16 (round 16): buffers whose kept set part 1 of the port decides, without the translator's module ---------- */

struct rk16_point { float pos[2], uv[2], k, pad; };   /* K16P: float2, float2, float (24 bytes, align 8) */
static const struct rk16_point rk16_pts[6] = {
   { { -1, -1 }, { 0.25f, 0.5f }, 0.75f, 0 }, { { 1, -1 }, { 0.25f, 0.5f }, 0.75f, 0 },
   { { -1, 1 }, { 0.25f, 0.5f }, 0.75f, 0 }, { { 1, -1 }, { 0.25f, 0.5f }, 0.75f, 0 },
   { { 1, 1 }, { 0.25f, 0.5f }, 0.75f, 0 }, { { -1, 1 }, { 0.25f, 0.5f }, 0.75f, 0 },
};
static uint8_t rk16_bytes[64 * 64];

static void
rk16_setup(struct rrun *r)
{
   for (unsigned i = 0; i < sizeof rk16_bytes; i++)
      rk16_bytes[i] = (uint8_t)(rnd() >> 24);
   r->vbuf[1] = rbuf(rk16_pts, sizeof rk16_pts);
   r->fbuf[2] = rbuf(rk16_bytes, sizeof rk16_bytes);
}

static bool
rk16_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         /* min(floor(position), 63): the pixel itself; the byte at x + y * 64 of the target's top-left-origin rows */
         const float want[4] = { rk16_bytes[py * 64 + px] / 255.0f, 0.25f, 0.5f, 0.75f };
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_k16b (round 16): a self loop and a selection whose buffers part 2 of the port decides ------------------------ */

static float rk16b_w[8][4];

static void
rk16b_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 8; i++)
      for (unsigned c = 0; c < 4; c++)
         rk16b_w[i][c] = (float)(int)(rnd() % 64) / 64.0f;   /* multiples of 1/64: the sums are exact in float */
   for (unsigned i = 0; i < sizeof rk16_bytes; i++)
      rk16_bytes[i] = (uint8_t)(rnd() >> 24);
   r->fbuf[0] = rbuf(rk16b_w, sizeof rk16b_w);
   r->fbuf[2] = rbuf(rk16_bytes, sizeof rk16_bytes);
}

static bool
rk16b_check(struct rrun *r)
{
   float acc[4] = { 0, 0, 0, 0 };
   for (unsigned i = 0; i < 8; i++)
      for (unsigned c = 0; c < 4; c++)
         acc[c] += rk16b_w[i][c] * (float)(i + 1);
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         /* the byte's float(b) / 255 as Apple's compiler writes it, a product with 1/255; fused or not, within 1e-5 */
         const float want[4] = { acc[0] + (px < 32 ? (float)rk16_bytes[py * 64 + px] * (1.0f / 255.0f) : 0.0f), acc[1], acc[2],
                                 acc[3] };
         if (!rwant(r, 0, px, py, want, 4, 1e-5f))
            return false;
      }
   return true;
}

/* ---- r_k16c (round 16): nested loops whose buffer part 3 of the port decides ---------------------------------------- */

static float rk16c_w[16][4];

static void
rk16c_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 16; i++)
      for (unsigned c = 0; c < 4; c++)
         rk16c_w[i][c] = (float)(int)(rnd() % 64) / 64.0f;   /* multiples of 1/64: every sum below is exact in float */
   r->fbuf[0] = rbuf(rk16c_w, sizeof rk16c_w);
}

static bool
rk16c_check(struct rrun *r)
{
   float acc[4] = { 0, 0, 0, 0 }, tmp[4];
   for (unsigned i = 0; i < 4; i++) {
      float row[4] = { 0, 0, 0, 0 };
      for (unsigned j = 0; j < 4; j++)
         for (unsigned c = 0; c < 4; c++)
            row[c] += rk16c_w[i * 4 + j][c] * (float)(j + 1);
      tmp[i] = row[0];
      for (unsigned c = 0; c < 4; c++)
         acc[c] += row[c] * (float)(i + 1);
   }
   const float want[4] = { acc[0] + tmp[0] * 0.0625f, acc[1] + tmp[1] * 0.0625f, acc[2] + tmp[2] * 0.0625f,
                           acc[3] + tmp[3] * 0.0625f };
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++)
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
   return true;
}

/* ---- r_k16d (round 16): nested loops with selections whose buffer part 4 of the port decides ------------------------- */

static void
rk16d_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 16; i++)
      for (unsigned c = 0; c < 4; c++)
         rk16c_w[i][c] = (float)(int)(rnd() % 64) / 64.0f;   /* multiples of 1/64: every sum below is exact in float */
   r->fbuf[0] = rbuf(rk16c_w, sizeof rk16c_w);
}

static bool
rk16d_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         /* the varying is the vertex's NDC position: at the pixel's centre, multiples of 1/64 never on a threshold */
         const float x = px_u(px) * 2 - 1, y = px_v(py) * 2 - 1;
         const float s = x > 0 ? (y > 0 ? (x > y + 0.01f ? 3.0f : 2.0f) : 1.0f) : 0.0f;
         const float k = x > 0.5f ? 2.0f : y > 0.5f ? 3.0f : 1.0f;
         float acc[4] = { 0, 0, 0, 0 };
         for (unsigned i = 0; i < 4; i++) {
            for (unsigned j = 0; j < 4; j++)
               for (unsigned c = 0; c < 4; c++)
                  acc[c] += rk16c_w[i * 4 + j][c] * k;
            for (unsigned c = 0; c < 4; c++)
               acc[c] *= 0.5f;
         }
         const float want[4] = { acc[0] + s, acc[1] + s, acc[2] + s, acc[3] + s };
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_k17 (round 17): switches, splits and a kept constant buffer whose kept set part 5 of the port decides ------- */

#define RK17_D 20u      /* the kept buffer's floats: indices 10 to 15 read it past its end */
static float rk17_w[8][4], rk17_d[RK17_D];
static int32_t rk17_ix[24];

static void
rk17_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 8; i++)
      for (unsigned c = 0; c < 4; c++)
         rk17_w[i][c] = (float)(int)(rnd() % 64) / 64.0f;   /* multiples of 1/64: every sum below is exact in float */
   for (unsigned i = 0; i < RK17_D; i++)
      rk17_d[i] = (float)(int)(rnd() % 64) / 64.0f + 1.0f;
   for (unsigned i = 0; i < 24; i++)
      rk17_ix[i] = (int32_t)(rnd() % 16u);
   rk17_ix[3] = 15;   /* past the end in every case that reads it */
   rk17_ix[7] = 9;    /* the last pair */
   r->fbuf[0] = rbuf(rk17_w, sizeof rk17_w);
   r->fbuf[1] = rbuf(rk17_ix, sizeof rk17_ix);
   r->fbuf[2] = rbuf(rk17_d, sizeof rk17_d);
}

static bool
rk17_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         /* the varying is the vertex's NDC position: at the pixel's centre q = px / 16, y > -0.5 for py < 48 */
         const int q = (int)(px / 16);
         const int k = q == 1 ? 4 : q == 2 ? 16 : q == 3 ? 20 : 0;
         float acc[4] = { 0, 0, 0, 0 };
         for (unsigned c = 0; c < 4; c++) {
            if (q == 1)
               acc[c] = rk17_w[1][c];
            else if (q == 2)
               acc[c] = rk17_w[7][c] * 0.25f + rk17_w[2][c] + rk17_w[3][c] + rk17_w[4][c];
            else if (q == 3) {
               acc[c] = rk17_w[7][c] + rk17_w[5][c] + rk17_w[6][c];
               for (unsigned j = 0; j < 3; j++)
                  acc[c] = acc[c] * 0.5f + rk17_w[j][c];
            }
         }
         float t[2] = { py < 48 ? rk17_w[7][2] : 0.0f, 0 };
         if (py < 48)
            for (int i = 0; i < 4; i++) {
               const unsigned at = (unsigned)rk17_ix[i + k];
               t[0] += at * 2 < RK17_D ? rk17_d[at * 2] : 0.0f;       /* past the end: 0 on both roads */
               t[1] += at * 2 + 1 < RK17_D ? rk17_d[at * 2 + 1] : 0.0f;
            }
         const float want[4] = { acc[0] + t[0], acc[1] + t[1], acc[2] + (float)k, acc[3] + 1.0f };
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_k17b (round 17): a helper with branches whose caller's buffer part 6 of the port decides ------------------- */

static float rk17b_w[4][4];

static void
rk17b_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 4; i++)
      for (unsigned c = 0; c < 4; c++)
         rk17b_w[i][c] = (float)(int)(rnd() % 64) / 64.0f;
   r->fbuf[0] = rbuf(rk17b_w, sizeof rk17b_w);
}

static bool
rk17b_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         /* the varying is the vertex's NDC position: at the pixel's centre, never on a threshold */
         const float x = px_u(px) * 2 - 1, y = px_v(py) * 2 - 1, add[4] = { x, y, 0.0f, 0.125f };
         float v[4];
         for (unsigned c = 0; c < 4; c++) {
            v[c] = rk17b_w[0][c] + rk17b_w[1][c] + rk17b_w[2][c] + rk17b_w[3][c];
            if (x > 0.25f) {
               v[c] *= 0.5f;
               if (y > 0.25f)
                  v[c] += 0.25f;
            }
            for (unsigned i = 0; i < 3; i++)
               v[c] = v[c] * 0.5f + add[c];
         }
         if (!rwant(r, 0, px, py, v, 4, 1e-5f))
            return false;
      }
   return true;
}

/* ---- r_k17c (round 17): loops entered from a conditional branch whose buffer part 7 of the port decides ------------ */

static float rk17c_w[8][4];

static void
rk17c_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 8; i++)
      for (unsigned c = 0; c < 4; c++)
         rk17c_w[i][c] = (float)(int)(rnd() % 64) / 64.0f;   /* multiples of 1/64: every value below is exact in float */
   r->fbuf[0] = rbuf(rk17c_w, sizeof rk17c_w);
}

static bool
rk17c_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         /* the varying is the vertex's NDC position: n = int(x * 4 + 4) = (2px + 1) / 16, m = int(y * 2 + 2), at the
          * pixel's centre never on a threshold */
         const float x = px_u(px) * 2 - 1, y = px_v(py) * 2 - 1;
         const int n = (int)(x * 4.0f + 4.0f), m = (int)(y * 2.0f + 2.0f);
         float v[4] = { 0, 0, 0, 0 };
         for (int i = 0; i < n; i++)
            for (unsigned c = 0; c < 4; c++)
               v[c] += rk17c_w[i][c];
         for (int i = 0; i < m; i++) {
            const float add[4] = { (float)i, 0.25f, 0.0f, 0.125f };
            for (unsigned c = 0; c < 4; c++)
               v[c] = v[c] * 0.5f + add[c];
         }
         if (!rwant(r, 0, px, py, v, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_k17e (round 17): a selection arm two tests share, whose buffer part 8 of the port decides ------------------- */

static float rk17e_w[8][4], rk17e_d[8];

static void
rk17e_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 8; i++)
      for (unsigned c = 0; c < 4; c++)
         rk17e_w[i][c] = (float)(int)(rnd() % 64) / 64.0f;
   for (unsigned i = 0; i < 8; i++)
      rk17e_d[i] = (i * 5u + 3u) % 3u ? 0.75f : 0.25f;
   r->fbuf[0] = rbuf(rk17e_w, sizeof rk17e_w);
   r->fbuf[1] = rbuf(rk17e_d, sizeof rk17e_d);
}

static bool
rk17e_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         /* the varying is the vertex's NDC position; the device buffer is read at the pixel's row (uint(position.y)) */
         const float x = px_u(px) * 2 - 1, y = px_v(py) * 2 - 1, uv[4] = { x, y, 0.0f, 1.0f };
         float v[4];
         for (unsigned c = 0; c < 4; c++) {
            if (x > 0.0f && rk17e_d[py & 7u] > 0.5f) {
               v[c] = rk17e_w[7][c];
               for (unsigned i = 0; i < 3; i++)
                  v[c] = v[c] * 0.5f + rk17e_w[i][c];
            } else {
               v[c] = rk17e_w[6][c] * 0.25f + uv[c];
            }
         }
         if (!rwant(r, 0, px, py, v, 4, 1e-5f))
            return false;
      }
   return true;
}

/* ---- r_k18, r_k18b (round 18): function constants with branches, whose buffers part 1 of the port decides ---------- */

static float rk18_w[8][4], rk18_x[2][4];
/* rk18_twice true and rk18_pick 2; rk18_twice false (extra disabled) and rk18_pick 5 */
static const struct fcset fc_k18a = { 2, { { 0, 1, { 1 } }, { 1, 4, { 2, 0, 0, 0 } } } };
static const struct fcset fc_k18b = { 2, { { 0, 1, { 0 } }, { 1, 4, { 5, 0, 0, 0 } } } };

static void
rk18_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 8; i++)
      for (unsigned c = 0; c < 4; c++)
         rk18_w[i][c] = (float)(int)(rnd() % 64) / 64.0f;
   for (unsigned i = 0; i < 2; i++)
      for (unsigned c = 0; c < 4; c++)
         rk18_x[i][c] = (float)(int)(rnd() % 64) / 64.0f;
   r->fbuf[0] = rbuf(rk18_w, sizeof rk18_w);
   r->fbuf[1] = rbuf(rk18_x, sizeof rk18_x);
}

static bool
rk18_check_fc(struct rrun *r, bool twice, unsigned pick)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float x = px_u(px) * 2 - 1;
         float v[4];
         for (unsigned c = 0; c < 4; c++) {
            v[c] = rk18_w[pick][c];
            for (unsigned i = 0; i < 4; i++)
               v[c] += rk18_w[i][c];
            if (twice) {
               v[c] *= 2.0f;
               for (unsigned j = 0; j < 2; j++)
                  v[c] = v[c] * 0.5f + rk18_x[j][c];
            }
            if (x > 0.0f)
               v[c] += rk18_w[4][c];
         }
         if (!rwant(r, 0, px, py, v, 4, 1e-6f))
            return false;
      }
   return true;
}

static bool
rk18_check_a(struct rrun *r)
{
   return rk18_check_fc(r, true, 2);
}

static bool
rk18_check_b(struct rrun *r)
{
   return rk18_check_fc(r, false, 5);
}

/* ---- r_k21 (round 21, kept-buffer port part C1): a disabled buffer argument read in code the constants keep ------ */
static float rk21_w[4][4];
static const struct fcset fc_k21 = { 1, { { 0, 1, { 0 } } } };
static void
rk21_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 4; i++)
      for (unsigned c = 0; c < 4; c++)
         rk21_w[i][c] = (float)(int)(rnd() % 64) / 64.0f;
   r->fbuf[0] = rbuf(rk21_w, sizeof rk21_w);
}
static bool
rk21_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         float v[4];
         for (unsigned c = 0; c < 4; c++)
            v[c] = rk21_w[0][c] + rk21_w[1][c] + rk21_w[2][c] + rk21_w[3][c];
         if (!rwant(r, 0, px, py, v, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_k21b (round 21, kept-buffer port part C1b): a helper past the translator's plan budget ---------------------- */
static float rk21b_w[4][4];
/* rk21b_word = 37 << 25 | 5: mode 37, the case `r = c * c + 38 / 64` */
static const struct fcset fc_k21b = { 1, { { 0, 4, { 0x05, 0x00, 0x00, 0x4a } } } };
static void
rk21b_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 4; i++)
      for (unsigned c = 0; c < 4; c++)
         rk21b_w[i][c] = (float)(int)(rnd() % 64) / 64.0f;
   r->fbuf[0] = rbuf(rk21b_w, sizeof rk21b_w);
}
static bool
rk21b_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         float v[4];
         for (unsigned c = 0; c < 4; c++) {
            const float s = rk21b_w[0][c] + rk21b_w[1][c] + rk21b_w[2][c] + rk21b_w[3][c];
            v[c] = (s * s + 38.0f / 64.0f) * 0.5f;
         }
         if (!rwant(r, 0, px, py, v, 4, 1e-5f))
            return false;
      }
   return true;
}
/* ---- r_k21c (round 21, part C1b on the Mac): the helper called through a helper with branches, a selection left ---- */
static float rk21c_w[4][4];
/* rk21c_word = 37 << 25 | 5: mode 37 (`r = c * c + 38 / 64`), flags 1 (the selection after the switch taken: its
 * condition c.w < 100 is the buffer's, which the fold does not know) */
static const struct fcset fc_k21c = { 1, { { 0, 4, { 0x05, 0x00, 0x00, 0x4a } } } };
static void
rk21c_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 4; i++)
      for (unsigned c = 0; c < 4; c++)
         rk21c_w[i][c] = (float)(int)(rnd() % 16) / 64.0f;   /* sums below 1: the middle helper's branch not taken */
   r->fbuf[0] = rbuf(rk21c_w, sizeof rk21c_w);
}
static bool
rk21c_check(struct rrun *r)
{
   float a[4], q[4], v[4];
   for (unsigned c = 0; c < 4; c++)
      a[c] = rk21c_w[0][c] + rk21c_w[1][c] + rk21c_w[2][c] + rk21c_w[3][c];
   static const float bias[4] = { 0.0625f, 0.125f, 0.1875f, 0.25f };
   static const unsigned swz[4] = { 1, 0, 3, 2 }, rot[4] = { 2, 3, 0, 1 };
   for (unsigned c = 0; c < 4; c++) {
      q[c] = a[c] * a[c] + 38.0f / 64.0f;
      q[c] = fabsf(q[c] * q[c] - a[swz[c]] * 0.125f) + bias[c];
   }
   for (unsigned c = 0; c < 4; c++)
      v[c] = q[c] * q[c] * 0.5f + a[rot[c]] * 0.03125f;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++)
         if (!rwant(r, 0, px, py, v, 4, 1e-5f))
            return false;
   return true;
}

/* ---- r_k22a (round 22, piece 1): a helper whose switch's default is a block of `unreachable` alone --------------- */
static float rk22a_w[4][4];
static void
rk22a_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 4; i++)
      for (unsigned c = 0; c < 4; c++)
         rk22a_w[i][c] = (float)(int)(rnd() % 64) / 64.0f;
   /* w[0].w's bits select the case: 0x3f000003 (just over 0.5), mode 3, `a * a` */
   const uint32_t bits = 0x3f000003u;
   memcpy(&rk22a_w[0][3], &bits, sizeof bits);
   r->fbuf[0] = rbuf(rk22a_w, sizeof rk22a_w);
}
static bool
rk22a_check(struct rrun *r)
{
   float v[4];
   for (unsigned c = 0; c < 4; c++) {
      const float a = ((rk22a_w[0][c] + rk22a_w[1][c]) + rk22a_w[2][c]) + rk22a_w[3][c];
      v[c] = a * a;
   }
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++)
         if (!rwant(r, 0, px, py, v, 4, 1e-5f))
            return false;
   return true;
}

/* ---- r_k22b (round 22, piece 1): Gradient::value's shape, a case tail shared on the way to an early return ------- */
static float rk22b_w[4][4];
static void
rk22b_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 4; i++)
      for (unsigned c = 0; c < 4; c++)
         rk22b_w[i][c] = (float)(int)(rnd() % 64) / 64.0f;
   /* w[0].w's bits select the case: 0x3f000002, mode 2 (its early return not taken: the sums stay under 100) */
   const uint32_t bits = 0x3f000002u;
   memcpy(&rk22b_w[0][3], &bits, sizeof bits);
   r->fbuf[0] = rbuf(rk22b_w, sizeof rk22b_w);
}
static bool
rk22b_check(struct rrun *r)
{
   float v[4];
   for (unsigned c = 0; c < 4; c++) {
      const float a = ((rk22b_w[0][c] + rk22b_w[1][c]) + rk22b_w[2][c]) + rk22b_w[3][c];
      v[c] = (a - 0.125f) * 2.0f;
   }
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++)
         if (!rwant(r, 0, px, py, v, 4, 1e-5f))
            return false;
   return true;
}


/* ---- r_k22c (round 22, piece 1, part c): Gradient::color's small stops walked with a byte cursor ------------------- */
/* mode 0x181: rk22c_shape's second switch case (bits 6-7 = 2), y = x - 1 (bit 10 clear), y + 0.5 (bits 8-9 = 1); the
 * cursor loop (bits 2-3 = 0) by 4 bytes (bit 4 clear); fold x * 0.5 (bits 0-1 = 1). The tables disabled. */
static const struct fcset fc_k22c = { 2, { { 0, 1, { 0 } }, { 1, 4, { 0x81, 0x01, 0x00, 0x00 } } } };
static float rk22c_w[4][4];
static uint16_t rk22c_stops[16][2];
static void
rk22c_setup(struct rrun *r)
{
   setup_quad(r);
   memset(rk22c_w, 0, sizeof rk22c_w);
   rk22c_w[0][0] = 1.25f + (float)(int)(rnd() % 4) * 0.125f;   /* x in [1.25, 1.625]: t in [0.375, 0.5625] */
   for (unsigned i = 0; i < 16; i++) {
      rk22c_stops[i][0] = f2h((float)i);
      rk22c_stops[i][1] = f2h((float)i * 0.125f + 0.0625f);
   }
   r->fbuf[0] = rbuf(rk22c_w, sizeof rk22c_w);
   r->fbuf[1] = rbuf(rk22c_stops, sizeof rk22c_stops);
}
static bool
rk22c_check(struct rrun *r)
{
   const float x = (rk22c_w[0][0] - 1.0f) + 0.5f, t = x * 0.5f;
   unsigned off = 0;
   int n = 6;
   float h = 0.0f;
   do {
      off += 4;
      h += h2f(rk22c_stops[off / 4][(off % 4) / 2]);
      n--;
   } while (n > 0 && h < t * 64.0f);
   const unsigned q = off / 4 + 1;
   const float v[4] = { h, h2f(rk22c_stops[q][0]), h2f(rk22c_stops[q][1]), t };
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++)
         if (!rwant(r, 0, px, py, v, 4, 1e-6f))
            return false;
   return true;
}

/* ---- r_k22d (round 22, piece 1, part c): sample_stops_binary's search over a device buffer of stops: kept -------- */
/* mode 0x10: an 8-byte stride (bit 4) */
static const struct fcset fc_k22d = { 1, { { 0, 4, { 0x10, 0x00, 0x00, 0x00 } } } };
static float rk22d_w[4][4];
static int16_t rk22d_cnt[4];
static uint16_t rk22d_stops[16][4];
static void
rk22d_setup(struct rrun *r)
{
   setup_quad(r);
   memset(rk22d_w, 0, sizeof rk22d_w);
   rk22d_w[0][0] = (float)(int)(rnd() % 30) * 0.5f + 0.25f;   /* t in [0.25, 14.75] */
   rk22d_cnt[0] = 16;
   for (unsigned i = 0; i < 16; i++) {
      rk22d_stops[i][0] = f2h((float)i);
      rk22d_stops[i][1] = f2h((float)i * 0.25f + 0.125f);
      rk22d_stops[i][2] = rk22d_stops[i][3] = 0;
   }
   r->fbuf[0] = rbuf(rk22d_w, sizeof rk22d_w);
   r->fbuf[1] = rbuf(rk22d_cnt, sizeof rk22d_cnt);
   r->fbuf[3] = rbuf(rk22d_stops, sizeof rk22d_stops);
}
static bool
rk22d_check(struct rrun *r)
{
   const float t = h2f(f2h(rk22d_w[0][0]));
   unsigned p = 0;
   int n = rk22d_cnt[0];
   while (n > 1) {
      const int mid = n >> 1;
      const unsigned q = p + (unsigned)mid;
      const bool left = h2f(f2h(h2f(rk22d_stops[q][0]) - t)) > 0.0f;
      p = left ? p : q;
      n = left ? mid : n - mid;
   }
   const float v[4] = { h2f(rk22d_stops[p][0]), h2f(rk22d_stops[p][1]), t, (float)n };
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++)
         if (!rwant(r, 0, px, py, v, 4, 1e-6f))
            return false;
   return true;
}

/* ---- r_k23a (round 23, piece 1): RenderBox's Tables, a structure of two fixed arrays read through a select ------- */
static uint32_t rk23_w[4];
static uint16_t rk23_tab[2][64];
static void
rk23_tables(struct rrun *r)
{
   memset(rk23_w, 0, sizeof rk23_w);
   rk23_w[0] = rnd() % 64;
   rk23_w[1] = rnd() % 2;
   for (unsigned a = 0; a < 2; a++)
      for (unsigned i = 0; i < 64; i++)
         rk23_tab[a][i] = f2h(0.25f + (float)(rnd() % 28) * 0.0625f);
   r->fbuf[0] = rbuf(rk23_w, sizeof rk23_w);
   r->fbuf[4] = rbuf(rk23_tab, sizeof rk23_tab);
}
static void
rk23a_setup(struct rrun *r)
{
   setup_quad(r);
   rk23_tables(r);
}
static bool
rk23a_check(struct rrun *r)
{
   const unsigned ix = rk23_w[0] & 63u, m = rk23_w[1];
   const float v[4] = { h2f(rk23_tab[m & 1u][ix]), h2f(rk23_tab[(m + 1u) & 1u][(ix + 1u) & 63u]), (float)ix, 1.0f };
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++)
         if (!rwant(r, 0, px, py, v, 4, 1e-6f))
            return false;
   return true;
}

/* ---- r_k24a, r_k24b (round 24): kept buffers by the frontend's own analysis, beside a [[front_facing]] argument ----- */
static bool
rk24_check(struct rrun *r)
{
   const unsigned ix = rk23_w[0] & 63u, m = rk23_w[1];
   const float w0 = rcol(r, 0, 0, 0)[3];   /* the face both roads see (1 front, 0.5 back), the same at every pixel */
   if (w0 != 1.0f && w0 != 0.5f)
      return false;
   const float v[4] = { h2f(rk23_tab[m & 1u][ix]), h2f(rk23_tab[0][(ix + 1u) & 63u]), (float)ix, w0 };
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++)
         if (!rwant(r, 0, px, py, v, 4, 1e-6f))
            return false;
   return true;
}

/* ---- r_k29_null, r_k29_null_ab (round 29): a pointer into a kept buffer tested against null -------
 * r_k29.metal: two device float4 arrays read at an index from data (buffers 4 and 5, kept on both roads), the second
 * one tested against null first, and a constant buffer under a gate the static initializer computes from whether a
 * function constant is defined (made without constants: present). The null test reads the buffer's address in the
 * table, as a pointer the table gives is tested; the plugin gives an unbound slot the sink buffer's address (never 0),
 * so an unbound buffer is not null on either road. _ab: the same through an argument buffer's scale and bias (an
 * argument kind the kept-buffer port does not cover). */
static uint32_t rk29_w[4];
static float rk29_tab[16][4], rk29_col[16][4], rk29_gate[4], rk29_ab[2];
static void
rk29_common(struct rrun *r, bool colors)
{
   setup_quad(r);
   rk29_w[0] = rnd() % 16;
   rk29_w[1] = rnd() % 16;
   rk29_w[2] = rk29_w[3] = 0;
   for (unsigned i = 0; i < 16; i++)
      for (unsigned c = 0; c < 4; c++) {
         rk29_tab[i][c] = (float)(1 + rnd() % 15) * 0.125f;
         rk29_col[i][c] = (float)(1 + rnd() % 7) * 0.25f;
      }
   for (unsigned c = 0; c < 4; c++)
      rk29_gate[c] = (float)(rnd() % 8) * 0.0625f;
   r->vbuf[1] = rbuf(rk29_w, sizeof rk29_w);
   r->vbuf[2] = rbuf(rk29_gate, sizeof rk29_gate);
   r->vbuf[4] = rbuf(rk29_tab, sizeof rk29_tab);
   if (colors)
      r->vbuf[5] = rbuf(rk29_col, sizeof rk29_col);
}
static void rk29_setup(struct rrun *r) { rk29_common(r, true); }
static void
rk29ab_setup(struct rrun *r)
{
   rk29_common(r, true);
   rk29_ab[0] = (float)(1 + rnd() % 4) * 0.5f;
   rk29_ab[1] = (float)(rnd() % 4) * 0.125f;
   r->vbuf[3] = rbuf(rk29_ab, sizeof rk29_ab);
}
static bool
rk29_want(struct rrun *r, const float *v)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++)
         if (!rwant(r, 0, px, py, v, 4, 1e-6f))
            return false;
   return true;
}
static bool
rk29_check(struct rrun *r)
{
   const unsigned ix = rk29_w[0] & 15u, jx = (ix + rk29_w[1]) & 15u;
   float v[4];
   for (unsigned c = 0; c < 4; c++)
      v[c] = rk29_tab[ix][c] * rk29_col[jx][c] + rk29_gate[c];
   return rk29_want(r, v);
}
static bool
rk29ab_check(struct rrun *r)
{
   const unsigned ix = rk29_w[0] & 15u, jx = (ix + rk29_w[1]) & 15u;
   float v[4];
   for (unsigned c = 0; c < 4; c++)
      v[c] = rk29_tab[ix][c] * rk29_ab[0] * rk29_col[jx][c] + rk29_ab[1];
   return rk29_want(r, v);
}

/* ---- r_k26, r_k26_release (round 26): a function without an oracle, made in the experimental mode ------------------
 * r_k26.metal: a grid of cells in a device int buffer (width, height, each cell's offset of its list in the same buffer),
 * each list a count and indices into a buffer of segments; the pointer to the pixel's list is null outside the grid (a
 * phi of a pointer into the grid and null), tested in the entry and again in a helper. The translator's lowered module
 * is not made (it errs: a logical pointer has no null), so a release plugin makes no pipeline of it on either road
 * (r_k26_release); a development plugin with NVMTL_AIR_NIR_NO_ORACLE=1 makes it on the road, every buffer at its address,
 * and the draw is compared with what the CPU computes here (r_k26). */
struct rk26_seg { float color[4]; float center[2]; float radius, weight; };
struct rk26_uni { float cells[2], bias[2], tint[4]; };
#define RK26_W 4
#define RK26_H 4
#define RK26_SEGS 8
static const struct rk26_uni rk26_u = { { 7, 7 }, { -1.5f, -1.5f }, { 1, 0.5f, 0.25f, 2 } };
static struct rk26_seg rk26_s[RK26_SEGS];
static int32_t rk26_grid[2 + RK26_W * RK26_H + RK26_W * RK26_H * 4];
static void
rk26_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < RK26_SEGS; i++)
      rk26_s[i] = (struct rk26_seg){ { i / 8.0f, (8 - i) / 16.0f, 0.25f * (i % 4), 1 }, { i * 0.125f, 0.5f - i * 0.0625f },
                                     0.5f, (i + 1) / 4.0f };
   memset(rk26_grid, 0, sizeof rk26_grid);
   rk26_grid[0] = RK26_W;
   rk26_grid[1] = RK26_H;
   unsigned at = 2 + RK26_W * RK26_H;
   for (unsigned y = 0; y < RK26_H; y++)
      for (unsigned x = 0; x < RK26_W; x++) {
         const unsigned n = (x + 2 * y) % 4;
         rk26_grid[2 + x + y * RK26_W] = (int32_t)at;
         rk26_grid[at++] = (int32_t)n;
         for (unsigned i = 0; i < n; i++)
            rk26_grid[at++] = (int32_t)((x * 3 + y * 5 + i) % RK26_SEGS);
      }
   r->fbuf[0] = rbuf(&rk26_u, sizeof rk26_u);
   r->fbuf[1] = rbuf(rk26_s, sizeof rk26_s);
   r->fbuf[2] = rbuf(rk26_grid, sizeof rk26_grid);
}
static bool
rk26_check(struct rrun *r)
{
   unsigned outside = 0, empty = 0, drawn = 0;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float uv[2] = { px_u(px), px_v(py) };
         const int cx = (int)floorf(uv[0] * rk26_u.cells[0] + rk26_u.bias[0]), cy = (int)floorf(uv[1] * rk26_u.cells[1] + rk26_u.bias[1]);
         float v[4] = { 0, 0, 0, 0.5f };
         if (cx < 0 || cy < 0 || cx >= RK26_W || cy >= RK26_H)
            outside++;   /* the pointer is null */
         else {
            const int32_t *list = rk26_grid + rk26_grid[2 + cx + cy * RK26_W];
            if (!list[0])
               empty++;
            else {
               float acc[4] = { 0, 0, 0, 0 };
               for (int i = 1; i <= list[0]; i++) {
                  const struct rk26_seg *sg = &rk26_s[list[i]];
                  for (unsigned c = 0; c < 4; c++)
                     acc[c] += sg->color[c] * sg->weight;
                  acc[0] += sg->center[0] * sg->radius;
                  acc[1] += sg->center[1] * sg->radius;
               }
               for (unsigned c = 0; c < 4; c++)
                  v[c] = acc[c] * rk26_u.tint[c];
               drawn++;
            }
         }
         if (!rwant(r, 0, px, py, v, 4, 1e-6f))
            return false;
      }
   if (!outside || !empty || !drawn) {
      snprintf(r->why, sizeof r->why, "the setup covers %u null, %u empty and %u drawn pixels: each kind must occur", outside,
               empty, drawn);
      return false;
   }
   return true;
}

/* r_k26_text (round 26): the system's text fragment itself (sa_text.metallib, PLUGIN_RUN_EXTRA_AIR) with our vertex stage,
 * made in the experimental mode and drawn with its uniforms zero (every pixel's cell 0, 0) over a grid of one cell whose
 * list is empty (the pointer not null, its count 0) on the left half of the draws and of no cell (the pointer null) on the
 * right: it returns 0 at every pixel either way (the AIR's own two early returns), which the CPU knows without its
 * math; r_k26 runs the rest of the shape */
static int32_t rk26t_grid[2][4] = { { 1, 1, 3, 0 }, { 0, 0, 0, 0 } };
static unsigned rk26t_half;
static void
rk26t_setup(struct rrun *r)
{
   setup_quad(r);
   static uint8_t zero[256];
   r->fbuf[0] = rbuf(zero, 192);
   r->fbuf[1] = rbuf(zero, 96 * 2);
   r->fbuf[2] = rbuf(rk26t_grid[rk26t_half], sizeof rk26t_grid[0]);
   r->fbuf[3] = rbuf(zero, 16);
   r->fbuf[4] = rbuf(zero, 16);
   rt_setup(r);
   MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:16 height:16 mipmapped:NO];
   td.usage = MTLTextureUsageShaderRead;
   td.storageMode = MTLStorageModePrivate;
   r->ftex[1] = [dev newTextureWithDescriptor:td];   /* the second texture argument: the same texels */
   r->tstage[1] = rbuf(r->tex, sizeof r->tex);
   r->tw[1] = r->th[1] = 16;
   r->tbpp[1] = 4;
   rk26t_half ^= 1;
}
static bool
rk26t_check(struct rrun *r)
{
   const float v[4] = { 0, 0, 0, 0 };
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++)
         if (!rwant(r, 0, px, py, v, 4, 0))
            return false;
   return true;
}

/* ---- r_k23b (round 23, piece 2): a texture and a sampler passed to a helper, beside piece 1's Tables ------------- */
static void
rk23b_setup(struct rrun *r)
{
   rt_setup(r);
   rk23_tables(r);
}
static bool
rk23b_check(struct rrun *r)
{
   const float k = h2f(rk23_tab[rk23_w[1] & 1u][rk23_w[0] & 63u]);
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float u = px_u(px), w = px_w(py);
         float v[4];
         for (unsigned c = 0; c < 4; c++)
            v[c] = h2f(f2h(h2f(f2h(rt_texel(r, (int)(u * 16), (int)(w * 16), c))) * k));
         if (!rwant(r, 0, px, py, v, 4, 2e-3f))
            return false;
      }
   return true;
}

/* ---- r_k23c (round 23, piece 3): a disabled texture passed to a helper that samples it under a state bit ---------- */
static const struct fcset fc_k23c = { 2, { { 0, 1, { 0 } }, { 1, 4, { 0x00, 0x00, 0x00, 0x00 } } } };

/* ---- r_k23e (round 23, piece 5a): a point coordinate under a gate the translator keeps; buffers beside it ------- */
static const struct fcset fc_k23e = { 4, { { 0, 1, { 0 } }, { 1, 1, { 1 } }, { 2, 1, { 2 } }, { 3, 1, { 0 } } } };
static uint32_t rk23e_w[4];
static float rk23e_d[8], rk23e_e[16];
static void
rk23e_setup(struct rrun *r)
{
   rpt_setup(r);
   memset(rk23e_w, 0, sizeof rk23e_w);
   rk23e_w[0] = rnd() % 16;
   for (unsigned i = 0; i < 8; i++)
      rk23e_d[i] = (float)(rnd() % 64) * 0.015625f;
   for (unsigned i = 0; i < 16; i++)
      rk23e_e[i] = (float)(rnd() % 64) * 0.015625f;
   r->fbuf[0] = rbuf(rk23e_w, sizeof rk23e_w);
   r->fbuf[3] = rbuf(rk23e_d, sizeof rk23e_d);
   r->fbuf[4] = rbuf(rk23e_e, sizeof rk23e_e);
}
static bool
rk23e_check(struct rrun *r)
{
   /* the translator's module: the point coordinate an OpUndef (the gate true by the constants: 0, 1, 2, 0), added to z
    * and w, which are not checked (the dumps of the two roads are compared byte for byte); x and y the buffers' values */
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float *want = clear_col;
         unsigned n = 4;
         float v[4] = { 0, 0, 0, 1 };
         for (unsigned i = 0; i < 4; i++) {
            const float x0 = rpt_px[2 * i] - 4, y0 = rpt_px[2 * i + 1] - 4;
            if (px >= x0 && px < x0 + 8 && py >= y0 && py < y0 + 8) {
               v[0] = rk23e_d[(2 * i) & 7u];
               v[1] = rk23e_e[rk23e_w[0] & 15u];
               want = v;
               n = 2;
            }
         }
         if (!rwant(r, 0, px, py, want, n, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_k23d (round 23, piece 4): a raw buffer of segments searched through a pointer phi, kept ------------------ */
static const struct fcset fc_k23d = { 1, { { 0, 4, { 0x00, 0x00, 0x00, 0x00 } } } };
struct rk23d_seg { int32_t count; float recip_n, p1[2], p2[2], p3[2]; };
static uint32_t rk23d_w[4];
static struct rk23d_seg rk23d_segs[9];
static void
rk23d_setup(struct rrun *r)
{
   setup_quad(r);
   memset(rk23d_w, 0, sizeof rk23d_w);
   rk23d_w[0] = rnd() % 8;
   memset(rk23d_segs, 0, sizeof rk23d_segs);
   rk23d_segs[0].count = 8;
   for (unsigned i = 0; i < 9; i++) {
      if (i)
         rk23d_segs[i].count = (int32_t)(2 * (i - 1));
      rk23d_segs[i].recip_n = 0.5f + (float)(rnd() % 4) * 0.25f;
      for (unsigned c = 0; c < 2; c++) {
         rk23d_segs[i].p1[c] = (float)(int)(rnd() % 64) * 0.125f;
         rk23d_segs[i].p2[c] = (float)(int)(rnd() % 64) * 0.125f;
         rk23d_segs[i].p3[c] = (float)(int)(rnd() % 64) * 0.125f;
      }
   }
   r->fbuf[0] = rbuf(rk23d_w, sizeof rk23d_w);
   r->fbuf[1] = rbuf(rk23d_segs, sizeof rk23d_segs);
}
static bool
rk23d_check(struct rrun *r)
{
   const int key = (int)(rk23d_w[0] & 255u);
   int n = rk23d_segs[0].count;
   unsigned p = 1;
   while (n > 1) {
      const int h = n >> 1;
      const unsigned q = p + (unsigned)h;
      const bool left = rk23d_segs[q].count > key;
      p = left ? p : q;
      n = left ? h : n - h;
   }
   const float v[4] = { rk23d_segs[p].p1[0] + rk23d_segs[p - 1].p3[0] * rk23d_segs[p].recip_n,
                        rk23d_segs[p].p1[1] + rk23d_segs[p - 1].p3[1] * rk23d_segs[p].recip_n, 0.0f, 1.0f };
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++)
         if (!rwant(r, 0, px, py, v, 4, 1e-5f))
            return false;
   return true;
}

/* ---- r_k18c (round 18): a device buffer passed to a helper with branches, whose buffer part 2 of the port decides -- */

static float rk18c_s[5][4], rk18c_w[2][4];

static void
rk18c_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 5; i++)
      for (unsigned c = 0; c < 4; c++)
         rk18c_s[i][c] = (float)(int)(rnd() % 64) / 64.0f;
   for (unsigned i = 0; i < 2; i++)
      for (unsigned c = 0; c < 4; c++)
         rk18c_w[i][c] = (float)(int)(rnd() % 64) / 64.0f;
   r->fbuf[0] = rbuf(rk18c_s, sizeof rk18c_s);
   r->fbuf[1] = rbuf(rk18c_w, sizeof rk18c_w);
}

static bool
rk18c_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float x = px_u(px) * 2 - 1, y = px_v(py) * 2 - 1;
         float v[4];
         for (unsigned c = 0; c < 4; c++) {
            float acc = rk18c_w[0][c], h = 0;
            if (y > 0.0f)
               acc += rk18c_w[1][c];
            for (unsigned i = 0; i < 3; i++)
               h += rk18c_s[i][c];
            if (x > 0.25f)
               h = h * 0.5f + rk18c_s[4][c];
            v[c] = acc + h;
         }
         if (!rwant(r, 0, px, py, v, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_k18d (round 18): a buffer a helper with branches reads at loaded indices, kept, part 2 of the port --------- */

static float rk18d_s[8][4], rk18d_w[2][4];
static const uint32_t rk18d_ix[2] = { 3, 14 };   /* & 7: 3 and 6 */

static void
rk18d_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 8; i++)
      for (unsigned c = 0; c < 4; c++)
         rk18d_s[i][c] = (float)(int)(rnd() % 64) / 64.0f;
   for (unsigned i = 0; i < 2; i++)
      for (unsigned c = 0; c < 4; c++)
         rk18d_w[i][c] = (float)(int)(rnd() % 64) / 64.0f;
   r->fbuf[0] = rbuf(rk18d_s, sizeof rk18d_s);
   r->fbuf[1] = rbuf(rk18d_ix, sizeof rk18d_ix);
   r->fbuf[2] = rbuf(rk18d_w, sizeof rk18d_w);
}

static bool
rk18d_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float x = px_u(px) * 2 - 1, y = px_v(py) * 2 - 1;
         float v[4];
         for (unsigned c = 0; c < 4; c++) {
            float acc = rk18d_w[0][c], h = rk18d_s[rk18d_ix[0] & 7u][c];
            if (y > 0.0f)
               acc += rk18d_w[1][c];
            if (x > 0.25f)
               h += rk18d_s[rk18d_ix[1] & 7u][c];
            v[c] = acc + h;
         }
         if (!rwant(r, 0, px, py, v, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_k18e (round 18): a constant structure the static initializer fills from constants (the structure fold) ---- */

static float rk18e_w[8][4];
static const int32_t rk18e_dyncfg[3] = { 0, 7, 0 };   /* never read: rk18e_dyn false */
/* rk18e_mode 1, rk18e_pick 2, rk18e_dyn false */
static const struct fcset fc_k18e = { 3, { { 0, 4, { 1, 0, 0, 0 } }, { 1, 4, { 2, 0, 0, 0 } }, { 2, 1, { 0 } } } };

static void
rk18e_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 8; i++)
      for (unsigned c = 0; c < 4; c++)
         rk18e_w[i][c] = (float)(int)(rnd() % 64) / 64.0f;
   r->fbuf[0] = rbuf(rk18e_w, sizeof rk18e_w);
   r->fbuf[1] = rbuf(rk18e_dyncfg, sizeof rk18e_dyncfg);
}

static bool
rk18e_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         float v[4];
         for (unsigned c = 0; c < 4; c++) {
            v[c] = rk18e_w[2][c];
            for (unsigned i = 0; i < 3; i++)
               v[c] += rk18e_w[i][c];
            v[c] *= 0.5f;
         }
         if (!rwant(r, 0, px, py, v, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_k18f (round 18): air.is_function_constant_defined of a constant not given -------------------------------- */

static float rk18f_w[8][4];
static const struct fcset fc_k18f = { 1, { { 0, 1, { 1 } } } };   /* rk18f_on true, rk18f_opt not given */

static void
rk18f_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned i = 0; i < 8; i++)
      for (unsigned c = 0; c < 4; c++)
         rk18f_w[i][c] = (float)(int)(rnd() % 64) / 64.0f;
   r->fbuf[0] = rbuf(rk18f_w, sizeof rk18f_w);
}

static bool
rk18f_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         float v[4];
         for (unsigned c = 0; c < 4; c++)
            v[c] = rk18f_w[0][c] + rk18f_w[4][c] + rk18f_w[5][c] + rk18f_w[1][c];
         if (!rwant(r, 0, px, py, v, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_texlocal (round 15): a texture handle stored into a local structure nothing reads it back from ------------------ */

static const float rtl_k[2] = { 0.5f, 0.75f };   /* the array's m[i] = k * (i + 1) */

static void
rtl_setup(struct rrun *r)
{
   rt_setup(r);
   r->fbuf[0] = rbuf(rtl_k, sizeof rtl_k);
}

static bool
rtl_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         /* clamp(uv * m0 + m1 / 8, m3 / 20, m4 * 0.24) at the pixel's centre, in texels: never on a texel edge */
         const float cx = fminf(fmaxf(px_u(px) * rtl_k[0] + rtl_k[0] * 2 * 0.125f, rtl_k[0] * 4 * 0.05f), rtl_k[0] * 5 * 0.24f);
         const float cy = fminf(fmaxf(px_w(py) * rtl_k[1] + rtl_k[1] * 2 * 0.125f, rtl_k[1] * 4 * 0.05f), rtl_k[1] * 5 * 0.24f);
         const int x = (int)floorf(cx * 16), y = (int)floorf(cy * 16);
         const float want[4] = { rt_texel(r, x, y, 0) + rtl_k[0] * 3 * 0.1f, rt_texel(r, x, y, 1) + rtl_k[1] * 3 * 0.1f,
                                 rt_texel(r, x, y, 2), rt_texel(r, x, y, 3) };
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_linkctor (round 15): a linked fragment whose two modules each run a static initializer ------------------------ */

static const struct fcset fc_linkctor = { 1, { { 0, 4, { 5 } } } };   /* rlc_n 5 */

static bool
rlc_check(struct rrun *r)
{
   /* rlc_n 5: the fragment's rlc_scale 5 / 8 and rlc_odd (0.75), the effect's rlcx_k (5 + 3) / 16 */
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float u = px_u(px), v = px_w(py);
         const float want[4] = { u * 0.625f + v * 0.5f, v * 0.625f + u * 0.5f, 0.75f + 0.5f, 1.0f };
         if (!rwant(r, 0, px, py, want, 4, 1e-5f))
            return false;
      }
   return true;
}

/* ---- r_linksamp: a linked visible function's constexpr sampler beside the fragment's own ---------------------------- */

static float
rls_texel(const struct rrun *r, int x, int y, unsigned c, bool repeat)
{
   if (repeat) {
      x = ((x % 16) + 16) % 16;
      y = ((y % 16) + 16) % 16;
   } else if (x < 0 || x > 15 || y < 0 || y > 15)
      return 0.0f;   /* clamp_to_zero: transparent black */
   return r->tex[(y * 16 + x) * 4 + c] / 255.0f;
}

static bool
rls_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         /* uv * 2 - 0.5 at the pixel's centre, in texels: never on a texel edge */
         const float tx = (px_u(px) * 2 - 0.5f) * 16, ty = (px_w(py) * 2 - 0.5f) * 16;
         const int x = (int)floorf(tx), y = (int)floorf(ty);
         float want[4];
         for (unsigned c = 0; c < 4; c++)
            want[c] = rls_texel(r, x, y, c, false) + 2 * rls_texel(r, x, y, c, true);
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_k31_link (round 31): a buffer handed only to a linked visible function that does not read it ------------- */

static void
rk31l_setup(struct rrun *r)
{
   rt_setup(r);
   static const uint8_t args[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
   r->fbuf[3] = rbuf(args, sizeof args);
}

static bool
rk31l_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         /* uv * 2 - 0.5 at the pixel's centre, in texels (never on a texel edge), sampled nearest with repeat */
         const float tx = (px_u(px) * 2 - 0.5f) * 16, ty = (px_w(py) * 2 - 0.5f) * 16;
         const int x = (int)floorf(tx), y = (int)floorf(ty);
         float want[4];
         for (unsigned c = 0; c < 4; c++)
            want[c] = rls_texel(r, x, y, c, true);
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_k31_choice (round 31): two textures in a linked effect's local layers, the one a run-time index picks ------ */

static bool
rk31c_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         /* uv * 2 - 0.5 at the pixel's centre, in texels (never on a texel edge), nearest with repeat, of texture px & 1 */
         const float tx = (px_u(px) * 2 - 0.5f) * 16, ty = (px_w(py) * 2 - 0.5f) * 16;
         const int x = (((int)floorf(tx) % 16) + 16) % 16, y = (((int)floorf(ty) % 16) + 16) % 16;
         float want[4];
         for (unsigned c = 0; c < 4; c++)
            want[c] = r->texn[px & 1u][(y * 16 + x) * 4 + c] / 255.0f;
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_handlechoice: a texture call through a phi of argument handles chosen by a known value ------------------- */

static void
rhc_setup(struct rrun *r)
{
   setup_quad(r);
   for (unsigned k = 0; k < 3; k++) {
      for (unsigned i = 0; i < sizeof r->texn[k]; i++)
         r->texn[k][i] = (uint8_t)(rnd() >> 24);
      MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:16 height:16 mipmapped:NO];
      td.usage = MTLTextureUsageShaderRead;
      td.storageMode = MTLStorageModePrivate;
      r->ftex[k] = [dev newTextureWithDescriptor:td];
      r->tstage[k] = rbuf(r->texn[k], sizeof r->texn[k]);
      r->tw[k] = r->th[k] = 16;
      r->tbpp[k] = 4;
   }
   for (unsigned k = 0; k < 2; k++) {
      MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
      sd.minFilter = sd.magFilter = k ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
      sd.sAddressMode = sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
      sd.normalizedCoordinates = YES;
      r->fsamp[k] = [dev newSamplerStateWithDescriptor:sd];
      [sd release];
   }
}

static float
rhc_texel(const struct rrun *r, unsigned k, int x, int y, unsigned c)
{
   x = x < 0 ? 0 : x > 15 ? 15 : x;
   y = y < 0 ? 0 : y > 15 ? 15 : y;
   return r->texn[k][(y * 16 + x) * 4 + c] / 255.0f;
}

static bool
rhc_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float u = px_u(px), w = px_w(py);
         const float tx = u * 16 - 0.5f, ty = w * 16 - 0.5f;
         const int x0 = (int)floorf(tx), y0 = (int)floorf(ty);
         const float fx = tx - x0, fy = ty - y0;
         float want[4];
         for (unsigned c = 0; c < 4; c++) {
            /* pick(2): texture 2 through sampler 1 (linear); pick(0): texture 0 through sampler 0 (nearest) */
            const float l = (1 - fy) * ((1 - fx) * rhc_texel(r, 2, x0, y0, c) + fx * rhc_texel(r, 2, x0 + 1, y0, c)) +
                            fy * ((1 - fx) * rhc_texel(r, 2, x0, y0 + 1, c) + fx * rhc_texel(r, 2, x0 + 1, y0 + 1, c));
            want[c] = l + 4 * rhc_texel(r, 0, (int)(u * 16), (int)(w * 16), c);
         }
         if (!rwant(r, 0, px, py, want, 4, 1.0f / 128))
            return false;
      }
   return true;
}

/* ---- r_argbuf: argument buffers in the vertex and the fragment function ------------------------------------------ */

/* metal-render/r_argbuf.metal, as Metal lays the argument buffers out in memory (tier 2). Textures (16x16 rgba8, all
 * reached only through argument buffers): 0 and 1 vts, 2 the vertex Inner's, 3 and 4 the VItems', 5 tex, 6 to 8 texs,
 * 9 the fragment Inner's, 10 and 11 the Items'. Samplers: 0 vs (nearest clamp), 1 smp (nearest clamp), 2 smps[0]
 * (nearest repeat), 3 smps[1] (nearest clamp), 4 the fragment Inner's (nearest mirrored repeat). Vertex buffers: 0 VArgs,
 * 1 the two VItems, 2 sel, then reached through addresses: 3 the positions, 4 the vertex Inner, 5 its data, 6 the
 * VItems' vectors. Fragment buffers: 0 FArgs, 1 the two Items, 2 sel, then through addresses: 3 the fragment Inner,
 * 4 its data, 5 the palette, 6 the Items' vectors. */
struct rab_vargs { uint64_t pos; float scale; uint32_t pad; uint64_t vts[2], vs, inner; };
struct rab_vinner { uint64_t t, data; };
struct rab_vitem { uint64_t v, t; };
struct rab_finner { uint64_t t, s, data; };
struct rab_fargs { uint64_t tex, smp, texs[3], smps[2], inner, pal; };
struct rab_fitem { uint64_t t, v; };
static const uint32_t rab_vsel[2] = { 1, 1 }, rab_fsel[3] = { 2, 0, 1 };

static uint64_t rab_tex(struct rrun *r, unsigned i) { r->ftex_ab |= 1u << i; return r->ftex[i].gpuResourceID._impl; }
static uint64_t rab_samp(struct rrun *r, unsigned i) { r->fsamp_ab |= 1u << i; return r->fsamp[i].gpuResourceID._impl; }
static uint64_t rab_vaddr(struct rrun *r, unsigned i, uint64_t off) { r->vbuf_ab |= 1u << i; return r->vbuf[i].gpuAddress + off; }
static uint64_t rab_faddr(struct rrun *r, unsigned i, uint64_t off) { r->fbuf_ab |= 1u << i; return r->fbuf[i].gpuAddress + off; }

static float *
rab_floats(unsigned n)
{
   static float v[4][64];
   static unsigned next;
   float *f = v[next++ & 3];
   for (unsigned i = 0; i < n; i++)
      f[i] = rndf(-2, 2);
   return f;
}

static void
rab_setup(struct rrun *r)
{
   for (unsigned k = 0; k < 12; k++) {
      for (unsigned i = 0; i < sizeof r->abt[k]; i++)
         r->abt[k][i] = (uint8_t)(rnd() >> 24);
      MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:16 height:16 mipmapped:NO];
      td.usage = MTLTextureUsageShaderRead;
      td.storageMode = MTLStorageModePrivate;
      r->ftex[k] = [dev newTextureWithDescriptor:td];
      r->tstage[k] = rbuf(r->abt[k], sizeof r->abt[k]);
      r->tw[k] = r->th[k] = 16;
      r->tbpp[k] = 4;
   }
   static const MTLSamplerAddressMode modes[5] = { MTLSamplerAddressModeClampToEdge, MTLSamplerAddressModeClampToEdge,
      MTLSamplerAddressModeRepeat, MTLSamplerAddressModeClampToEdge, MTLSamplerAddressModeMirrorRepeat };
   for (unsigned k = 0; k < 5; k++) {
      MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
      sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterNearest;
      sd.sAddressMode = sd.tAddressMode = modes[k];
      sd.normalizedCoordinates = YES;
      sd.supportArgumentBuffers = YES;
      r->fsamp[k] = [dev newSamplerStateWithDescriptor:sd];
      [sd release];
   }
   float pos[12];
   for (unsigned i = 0; i < 12; i++)
      pos[i] = quad[i] * 0.5f;
   r->vbuf[3] = rbuf(pos, sizeof pos);
   r->vbuf[5] = rbuf(rab_floats(8), 8 * 4);
   r->vbuf[6] = rbuf(rab_floats(32), 32 * 4);
   const struct rab_vinner vin = { rab_tex(r, 2), rab_vaddr(r, 5, 0) };
   r->vbuf[4] = rbuf(&vin, sizeof vin);
   const struct rab_vargs va = { rab_vaddr(r, 3, 0), 2.0f, 0, { rab_tex(r, 0), rab_tex(r, 1) }, rab_samp(r, 0), rab_vaddr(r, 4, 0) };
   r->vbuf[0] = rbuf(&va, sizeof va);
   const struct rab_vitem vit[2] = { { rab_vaddr(r, 6, 0), rab_tex(r, 3) }, { rab_vaddr(r, 6, 64), rab_tex(r, 4) } };
   r->vbuf[1] = rbuf(vit, sizeof vit);
   r->vbuf[2] = rbuf(rab_vsel, sizeof rab_vsel);
   r->fbuf[4] = rbuf(rab_floats(32), 32 * 4);
   r->fbuf[5] = rbuf(rab_floats(16), 16 * 4);
   r->fbuf[6] = rbuf(rab_floats(32), 32 * 4);
   const struct rab_finner fin = { rab_tex(r, 9), rab_samp(r, 4), rab_faddr(r, 4, 0) };
   r->fbuf[3] = rbuf(&fin, sizeof fin);
   const struct rab_fargs fa = { rab_tex(r, 5), rab_samp(r, 1), { rab_tex(r, 6), rab_tex(r, 7), rab_tex(r, 8) },
                                 { rab_samp(r, 2), rab_samp(r, 3) }, rab_faddr(r, 3, 0), rab_faddr(r, 5, 0) };
   r->fbuf[0] = rbuf(&fa, sizeof fa);
   const struct rab_fitem fit[2] = { { rab_tex(r, 10), rab_faddr(r, 6, 0) }, { rab_tex(r, 11), rab_faddr(r, 6, 64) } };
   r->fbuf[1] = rbuf(fit, sizeof fit);
   r->fbuf[2] = rbuf(rab_fsel, sizeof rab_fsel);
}

static float
rab_texel(const struct rrun *r, unsigned k, int x, int y, unsigned c)
{
   return r->abt[k][(y * 16 + x) * 4 + c] / 255.0f;
}

/* texture k sampled nearest at (u, v): 0 clamp to edge, 1 repeat, 2 mirrored repeat */
static float
rab_nearest(const struct rrun *r, unsigned k, float u, float v, unsigned mode, unsigned c)
{
   int xy[2] = { (int)floorf(u * 16), (int)floorf(v * 16) };
   for (unsigned a = 0; a < 2; a++) {
      int i = xy[a];
      if (mode == 0)
         i = i < 0 ? 0 : i > 15 ? 15 : i;
      else if (mode == 1)
         i = ((i % 16) + 16) % 16;
      else {
         i = ((i % 32) + 32) % 32;
         i = i >= 16 ? 31 - i : i;
      }
      xy[a] = i;
   }
   return rab_texel(r, k, xy[0], xy[1], c);
}

static bool
rab_check(struct rrun *r)
{
   const float *vdata = r->vbuf[5].contents, *vv = r->vbuf[6].contents;
   const float *fdata = r->fbuf[4].contents, *pal = r->fbuf[5].contents, *fv = r->fbuf[6].contents;
   float vc[4];
   for (unsigned c = 0; c < 4; c++)
      vc[c] = rab_texel(r, rab_vsel[0], 3, 5, c) + rab_nearest(r, 0, 0.3f, 0.7f, 0, c) + rab_texel(r, 2, 2, 1, c) +
              vdata[rab_vsel[1] * 4 + c] + vv[rab_vsel[1] * 16 + c] + rab_texel(r, 3 + rab_vsel[1], 6, 6, c);
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float u = px_u(px), w = px_w(py);
         const unsigned k = (px + py) & 1u, it = rab_fsel[2] ^ k;
         float want[4];
         for (unsigned c = 0; c < 4; c++)
            want[c] = rab_nearest(r, 5, u, w, 0, c) + rab_texel(r, 6 + rab_fsel[k], px / 4, py / 4, c) * 2 +
                      rab_nearest(r, 7, u * 1.5f, w * 1.5f, k ? 0 : 1, c) + rab_nearest(r, 9, u * 2 - 0.5f, w * 2 - 0.5f, 2, c) * 0.5f +
                      fdata[(px & 7u) * 4 + c] + pal[(py & 3u) * 4 + c] + rab_texel(r, 10 + it, px / 4, py / 4, c) +
                      fv[it * 16 + (px & 3u) * 4 + c] + vc[c];
         if (!rwant(r, 0, px, py, want, 4, 4e-5f))
            return false;
      }
   return true;
}

/* ---- r_argbuf_reuse: r_argbuf after samplers of other states held heap slots and were released ------------------- */

/* Six samplers (linear, each with its own address mode: no state r_argbuf uses) each take a heap slot through its
 * gpuResourceID and are released before the next is made, then r_argbuf's five are made. A heap slot names one sampler
 * state for the process (nvmtl_vk_bindless_sampler_slot): two of these eleven samplers may share a slot only when
 * their states are the same. Before round 9 the last release destroyed the VkSampler under its slot, and a sampler of
 * another state made at the same handle was given that slot, its descriptor naming the destroyed one (r_argbuf's
 * samplers read as nearest repeat, about one setup in ten when its resources are made again in one process). */
static void
rsr_setup(struct rrun *r)
{
   static const MTLSamplerAddressMode modes[6] = { MTLSamplerAddressModeRepeat, MTLSamplerAddressModeMirrorRepeat,
      MTLSamplerAddressModeClampToEdge, MTLSamplerAddressModeMirrorClampToEdge, MTLSamplerAddressModeClampToZero,
      MTLSamplerAddressModeClampToBorderColor };
   static const char *const names[6] = { "linear repeat", "linear mirrored_repeat", "linear clamp_to_edge",
                                         "linear mirrored_clamp_to_edge", "linear clamp_to_zero", "linear clamp_to_border (white)" };
   static const char *const rnames[3] = { "nearest clamp_to_edge", "nearest repeat", "nearest mirrored_repeat" };
   static const unsigned rstate[5] = { 0, 0, 1, 0, 2 };   /* rab_setup's samplers: modes[] there */
   uint32_t slot[11];
   unsigned state[11];
   for (unsigned k = 0; k < 6; k++) {
      MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
      sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
      sd.sAddressMode = sd.tAddressMode = modes[k];
      sd.borderColor = MTLSamplerBorderColorOpaqueWhite;
      sd.normalizedCoordinates = YES;
      sd.supportArgumentBuffers = YES;
      id<MTLSamplerState> s = [dev newSamplerStateWithDescriptor:sd];
      [sd release];
      slot[k] = (uint32_t)s.gpuResourceID._impl;
      state[k] = 3 + k;
      [s release];
   }
   rab_setup(r);
   for (unsigned i = 0; i < 5; i++) {
      slot[6 + i] = (uint32_t)r->fsamp[i].gpuResourceID._impl;
      state[6 + i] = rstate[i];
   }
   for (unsigned a = 0; a < 11 && !r->pre[0]; a++)
      for (unsigned b = a + 1; b < 11; b++)
         if (slot[a] && slot[a] == slot[b] && state[a] != state[b]) {
            snprintf(r->pre, sizeof r->pre, "heap slot %u given to a %s sampler and then to a %s one", slot[a],
                     state[a] >= 3 ? names[state[a] - 3] : rnames[state[a]], state[b] >= 3 ? names[state[b] - 3] : rnames[state[b]]);
            break;
         }
}

static bool
rsr_check(struct rrun *r)
{
   if (r->pre[0]) {
      snprintf(r->why, sizeof r->why, "%s", r->pre);
      return false;
   }
   return rab_check(r);
}

/* ---- the table ---------------------------------------------------------------------------------------------------- */

#define F32 MTLPixelFormatRGBA32Float
#define NOC MTLPixelFormatInvalid
/* ---- r_tess (round 10): post-tessellation vertex functions ---------------------------------------------------------
 *
 * Two quad patches side by side (control points pulled per control point, a tint per patch, the patch id), every
 * factor the same. Their corners map (u, v) onto the screen affinely, so a varying that is f(u) + g(v) is, after the
 * rasterizer, the piecewise-linear interpolation of f and g at the tessellator's vertices whatever triangles it makes
 * of them: with integer spacing and n segments, the nodes i/n exactly (tq_check); with fractional spacing, nodes of two
 * lengths placed symmetrically, which a function symmetric about 1/2 shows (tq_frac_check). The triangle patches'
 * factors come from a kernel, one patch at 0 (not drawn); their varyings are affine in the barycentrics, exact. */

struct tq_cpv { float pos[4], st[2], pad[2]; };
/* pixels [x0, x1) x [y0, y1); pixel (30, 40), which PLUGIN_RUN_CORRUPT changes, inside the first */
static const unsigned tq_x0[2] = { 6, 36 }, tq_x1[2] = { 34, 60 }, tq_y0 = 8, tq_y1 = 56;

static void
tq_vdesc(MTLVertexDescriptor *vd)
{
   vd.attributes[0].format = MTLVertexFormatFloat4;
   vd.attributes[0].offset = 0;
   vd.attributes[0].bufferIndex = 0;
   vd.attributes[1].format = MTLVertexFormatFloat2;
   vd.attributes[1].offset = 16;
   vd.attributes[1].bufferIndex = 0;
   vd.layouts[0].stride = sizeof(struct tq_cpv);
   vd.layouts[0].stepFunction = MTLVertexStepFunctionPerPatchControlPoint;
   vd.attributes[2].format = MTLVertexFormatFloat4;
   vd.attributes[2].offset = 0;
   vd.attributes[2].bufferIndex = 2;
   vd.layouts[2].stride = 16;
   vd.layouts[2].stepFunction = MTLVertexStepFunctionPerPatch;
}

static void
tq_setup(struct rrun *r)
{
   struct tq_cpv cp[8];
   float tint[2][4];
   for (unsigned p = 0; p < 2; p++) {
      const float x0 = tq_x0[p] / 32.0f - 1, x1 = tq_x1[p] / 32.0f - 1, yb = 1 - tq_y1 / 32.0f, yt = 1 - tq_y0 / 32.0f;
      const float c[4][2] = { { x0, yb }, { x1, yb }, { x1, yt }, { x0, yt } }, st[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
      for (unsigned k = 0; k < 4; k++)
         cp[4 * p + k] = (struct tq_cpv){ { c[k][0], c[k][1], 0.0f, 1.0f }, { st[k][0], st[k][1] }, { 0, 0 } };
      tint[p][0] = 0.25f + 0.5f * p;
      tint[p][1] = tint[p][2] = tint[p][3] = 0;
   }
   r->vbuf[0] = rbuf(cp, sizeof cp);
   r->vbuf[2] = rbuf(tint, sizeof tint);
   const uint16_t f = half_bits(r->t->tess->factor);
   uint16_t fac[2][6];
   for (unsigned p = 0; p < 2; p++)
      for (unsigned k = 0; k < 6; k++)
         fac[p][k] = f;
   r->tfac = rbuf(fac, sizeof fac);
}

/* the piecewise-linear interpolation of the function at nodes i/n */
static float tq_sq(float x) { return x * x; }
static float tq_cube(float x) { return x * x * x; }
static float tq_mid(float x) { return (x - 0.5f) * (x - 0.5f); }
static float
tq_pl(float (*f)(float), unsigned n, float x)
{
   unsigned k = (unsigned)floorf(x * n);
   if (k >= n)
      k = n - 1;
   const float a = (float)k / n, b = (float)(k + 1) / n;
   return f(a) + (f(b) - f(a)) * (x - a) * n;
}

/* the patch pixel (px, py) is in, -1 outside both by more than 1.5 pixels, -2 near an edge; its (u, v) */
static int
tq_where(unsigned px, unsigned py, float *u, float *v)
{
   const float x = px + 0.5f, y = py + 0.5f;
   for (int p = 0; p < 2; p++) {
      if (x > tq_x0[p] - 1.5f && x < tq_x1[p] + 1.5f && y > tq_y0 - 1.5f && y < tq_y1 + 1.5f) {
         if (x < tq_x0[p] + 1.5f || x > tq_x1[p] - 1.5f || y < tq_y0 + 1.5f || y > tq_y1 - 1.5f)
            return -2;
         *u = (x - tq_x0[p]) / (float)(tq_x1[p] - tq_x0[p]);
         *v = (tq_y1 - y) / (float)(tq_y1 - tq_y0);
         return p;
      }
   }
   return -1;
}

static bool
tq_common(struct rrun *r, int p, unsigned px, unsigned py, float u, float v)
{
   const struct rtess *ts = r->t->tess;
   const float *a = rcol(r, 0, px, py), *b = rcol(r, 1, px, py);
   const float tint = 0.25f + 0.5f * p + (float)p;
   if (fabsf(a[2] - tint) > 1e-6f || a[3] != (float)ts->front) {
      snprintf(r->why, sizeof r->why, "patch %d pixel (%u,%u): tint and patch id %.7g (want %.7g), front_facing %g (want %d)", p, px,
               py, a[2], tint, a[3], ts->front);
      return false;
   }
   const float uv[2] = { u, v };
   for (unsigned c = 0; c < 2; c++)
      if (fabsf(b[2 + c] - uv[c]) > 2e-5f) {
         snprintf(r->why, sizeof r->why, "patch %d pixel (%u,%u): %s %.7g, want %.7g (the position in the patch, interpolated)", p, px, py,
                  c ? "v" : "u", b[2 + c], uv[c]);
         return false;
      }
   return true;
}

static bool
tq_check(struct rrun *r)
{
   const unsigned n = r->t->tess->segments;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         float u = 0, v = 0;
         const int p = tq_where(px, py, &u, &v);
         if (p == -2)
            continue;
         if (p < 0) {
            if (!rwant(r, 0, px, py, clear_col, 4, 0) || !rwant(r, 1, px, py, clear_col, 4, 0))
               return false;
            continue;
         }
         if (!tq_common(r, p, px, py, u, v))
            return false;
         const float a[2] = { tq_pl(tq_sq, n, u), tq_pl(tq_cube, n, v) }, b[2] = { tq_pl(tq_mid, n, u), tq_pl(tq_mid, n, v) };
         if (!rwant(r, 0, px, py, a, 2, 2e-5f) || !rwant(r, 1, px, py, b, 2, 2e-5f))
            return false;
      }
   return true;
}

/* fractional spacing: each patch's (u - 1/2)^2 and (v - 1/2)^2 the same at mirrored pixels (the tessellator's nodes are
 * symmetric), and not the uniform subdivision of the factor rounded up (the shorter segments are there) */
static bool
tq_frac_check(struct rrun *r)
{
   const unsigned n = r->t->tess->segments;
   float apart = 0;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         float u = 0, v = 0;
         const int p = tq_where(px, py, &u, &v);
         if (p == -2)
            continue;
         if (p < 0) {
            if (!rwant(r, 0, px, py, clear_col, 4, 0) || !rwant(r, 1, px, py, clear_col, 4, 0))
               return false;
            continue;
         }
         if (!tq_common(r, p, px, py, u, v))
            return false;
         const unsigned mx = tq_x0[p] + tq_x1[p] - 1 - px, my = tq_y0 + tq_y1 - 1 - py;
         const float *b = rcol(r, 1, px, py), *bx = rcol(r, 1, mx, py), *by = rcol(r, 1, px, my);
         if (fabsf(b[0] - bx[0]) > 2e-5f || fabsf(b[1] - by[1]) > 2e-5f) {
            snprintf(r->why, sizeof r->why, "patch %d pixel (%u,%u): (u-1/2)^2 %.7g at its mirror (%u,%u) %.7g, (v-1/2)^2 %.7g at (%u,%u) "
                     "%.7g: the segments are not symmetric", p, px, py, b[0], mx, py, bx[0], b[1], px, my, by[1]);
            return false;
         }
         apart = fmaxf(apart, fabsf(b[0] - tq_pl(tq_mid, n, u)));
      }
   if (apart < 1e-3f) {
      snprintf(r->why, sizeof r->why, "the image is the uniform subdivision in %u segments (%.3g at most from it): no fractional spacing", n, apart);
      return false;
   }
   return true;
}

struct tt_cpv { float pos[2], pad[2], col[4]; };
static const float tt_lv[3] = { 2.0f, 5.0f, 0.0f };   /* the kernel's factors: patch 2 at 0 is not drawn */

static void
tt_vdesc(MTLVertexDescriptor *vd)
{
   vd.attributes[0].format = MTLVertexFormatFloat2;
   vd.attributes[0].offset = 0;
   vd.attributes[0].bufferIndex = 0;
   vd.attributes[1].format = MTLVertexFormatFloat4;
   vd.attributes[1].offset = 16;
   vd.attributes[1].bufferIndex = 0;
   vd.layouts[0].stride = sizeof(struct tt_cpv);
   vd.layouts[0].stepFunction = MTLVertexStepFunctionPerPatchControlPoint;
}

/* patch k, instance i: the pixels (4 + 20k, 4 + 32i), (20 + 20k, 4 + 32i), (4 + 20k, 28 + 32i) */
static void
tt_corner(unsigned k, unsigned c, float px[2])
{
   px[0] = 4.0f + 20.0f * k + (c == 1 ? 16.0f : 0.0f);
   px[1] = 4.0f + (c == 2 ? 24.0f : 0.0f);
}

static void
tt_setup(struct rrun *r)
{
   struct tt_cpv cp[9];
   for (unsigned k = 0; k < 3; k++)
      for (unsigned c = 0; c < 3; c++) {
         float px[2];
         tt_corner(k, c, px);
         cp[3 * k + c] = (struct tt_cpv){ { px[0] / 32.0f - 1, 1 - px[1] / 32.0f }, { 0, 0 },
                                          { rndf(0, 1), rndf(0, 1), rndf(0, 1), rndf(0, 1) } };
      }
   r->vbuf[0] = rbuf(cp, sizeof cp);
   static const float shift[2][4] = { { 0, 0, 0, 0 }, { 0, -1, 0, 0 } };
   r->vbuf[1] = rbuf(shift, sizeof shift);
   r->tfac = rbuf(NULL, 3 * 8);
   memset(r->tfac.contents, 0xff, 3 * 8);   /* the kernel writes every factor */
   r->tfac_in = rbuf(tt_lv, sizeof tt_lv);
   NSError *e = nil;
   id<MTLFunction> kf = [r->lib newFunctionWithName:@"tt_factors"];
   r->tfac_cps = kf ? [dev newComputePipelineStateWithFunction:kf error:&e] : nil;
   [kf release];
   if (!r->tfac_cps)
      snprintf(r->pre, sizeof r->pre, "no pipeline of the factor kernel tt_factors: %s", e.localizedDescription.UTF8String ?: "?");
   _Static_assert(sizeof cp == sizeof r->tcp, "the control points kept for the check");
   memcpy(r->tcp, cp, sizeof cp);
}

static bool
tt_check(struct rrun *r)
{
   if (r->pre[0]) {
      snprintf(r->why, sizeof r->why, "%s", r->pre);
      return false;
   }
   const struct tt_cpv *cp = (const struct tt_cpv *)r->tcp;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         int hit = -1, near = 0;
         float bary[3], hb[3];
         unsigned hk = 0, hi = 0;
         for (unsigned i = 0; i < 2; i++)
            for (unsigned k = 0; k < 3; k++) {
               float s[3][2];
               for (unsigned c = 0; c < 3; c++) {
                  tt_corner(k, c, s[c]);
                  s[c][1] += 32.0f * i;
               }
               const int w = tri_where(s, px, py, bary);
               if (w == 1) {
                  hit = 1, hk = k, hi = i;
                  memcpy(hb, bary, sizeof hb);
               } else if (w == 0)
                  near = 1;
            }
         if (near)
            continue;
         if (hit < 0 || hk == 2) {   /* outside every patch, or in the one whose factors are 0 */
            if (!rwant(r, 0, px, py, clear_col, 4, 0))
               return false;
            continue;
         }
         float want[4];
         for (unsigned c = 0; c < 4; c++)
            want[c] = cp[3 * hk].col[c] * hb[0] + cp[3 * hk + 1].col[c] * hb[1] + cp[3 * hk + 2].col[c] * hb[2];
         want[3] += 10.0f * hk + 100.0f * hi;
         if (!rwant(r, 0, px, py, want, 4, 1e-4f)) {
            snprintf(r->why + strlen(r->why), sizeof r->why - strlen(r->why), " (patch %u, instance %u)", hk, hi);
            return false;
         }
      }
   return true;
}

/* ---- r_rog (round 10): raster order groups on a colour input, a written texture and a device buffer ---------------- */

static const float rrog_k[2][4] = { { 0.0625f, 0.125f, 0, 0.25f }, { 0.5f, 0.0f, 0.375f, 0.0f } };

static void
rrog_setup(struct rrun *r)
{
   setup_quad(r);
   r->fbuf[0] = rbuf(rrog_k, sizeof rrog_k);
   MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float width:RW height:RH mipmapped:NO];
   td.usage = MTLTextureUsageShaderWrite;
   td.storageMode = MTLStorageModePrivate;
   r->ftex[0] = [dev newTextureWithDescriptor:td];
}

static bool
rrog_check(struct rrun *r)
{
   const bool off = rfetch_off(), copies = rfetch_mode() == 2;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float src0[4] = { px_u(px), px_w(py), 0.25f, 1 }, src1[4] = { px_u(px), px_w(py), 0.75f, 1 };
         float want[4];
         for (unsigned c = 0; c < 4; c++) {
            const float c1 = (off ? 0.0f : clear_col[c]) * 0.5f + src0[c] * 0.5f + rrog_k[0][c];
            want[c] = (off ? 0.0f : copies ? clear_col[c] : c1) * 0.5f + src1[c] * 0.5f + rrog_k[1][c];
         }
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_kept (round 10): stores and 64-bit values in buffers the translator keeps descriptors --------------------- */

#define RK_PAL 3000u    /* ulongs, and 4 bytes more: element 3000 straddles the end */
#define RK_OUTF 3500u   /* floats */
#define RK_OUT64 2500u  /* ulongs, and 4 bytes more: element 2500 straddles the end */
static uint64_t rk_pal(uint32_t i) { return (uint64_t)(i * 3u + 1u) | (uint64_t)(i * 7u + 5u) << 32; }
static uint32_t rk_idx(uint32_t p) { return (p * 1103u + 17u) % 4096u; }   /* a permutation of the 4096 pixels */

static void
rk_setup(struct rrun *r)
{
   setup_quad(r);
   uint32_t idx[RW * RH];
   for (uint32_t p = 0; p < RW * RH; p++)
      idx[p] = rk_idx(p);
   r->fbuf[0] = rbuf(idx, sizeof idx);
   r->fbuf[1] = rbuf(NULL, RK_PAL * 8 + 4);
   uint64_t *pal = r->fbuf[1].contents;
   for (uint32_t i = 0; i < RK_PAL; i++)
      pal[i] = rk_pal(i);
   memset((uint8_t *)r->fbuf[1].contents + RK_PAL * 8, 0x5a, 4);   /* the straddling element's low word */
   r->fbuf[2] = rbuf(NULL, RK_OUTF * 4);
   memset(r->fbuf[2].contents, 0xab, RK_OUTF * 4);
   r->fbuf[3] = rbuf(NULL, RK_OUT64 * 8 + 4);
   memset(r->fbuf[3].contents, 0xab, RK_OUT64 * 8 + 4);
}

static bool
rk_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const uint32_t k = rk_idx(py * RW + px);
         const uint64_t v = k < RK_PAL ? rk_pal(k) : 0;   /* past the end, the straddling element too: 0 */
         const float want[4] = { (float)(uint32_t)v, (float)(uint32_t)(v >> 32), (float)k, 1 };
         if (!rwant(r, 0, px, py, want, 4, 0))
            return false;
      }
   const float *outf = r->fbuf[2].contents;
   for (uint32_t k = 0; k < RK_OUTF; k++) {
      const uint64_t v = k < RK_PAL ? rk_pal(k) : 0;
      const float want = (float)(uint32_t)(v & 0xffff) * 0.5f;
      if (outf[k] != want) {
         snprintf(r->why, sizeof r->why, "float buffer element %u: %.9g, want %.9g", k, outf[k], want);
         return false;
      }
   }
   const uint64_t *o64 = r->fbuf[3].contents;
   for (uint32_t k = 0; k < RK_OUT64; k++) {
      const uint64_t want = (k < RK_PAL ? rk_pal(k) : 0) ^ 0x0123456789abcdefull;
      if (o64[k] != want) {
         snprintf(r->why, sizeof r->why, "ulong buffer element %u: %#llx, want %#llx", k, (unsigned long long)o64[k],
                  (unsigned long long)want);
         return false;
      }
   }
   const uint8_t *tail = (const uint8_t *)r->fbuf[3].contents + RK_OUT64 * 8;   /* one 64-bit store, out of range: none */
   for (unsigned b = 0; b < 4; b++)
      if (tail[b] != 0xab) {
         snprintf(r->why, sizeof r->why, "the straddling ulong's byte %u was written (%#x): a 64-bit store split in words", b, tail[b]);
         return false;
      }
   return true;
}

/* ---- r_k30_wide, r_k30_store, r_k30_choice, r_k30_argbuf (round 30): the descriptor retry's doubts, decided by the frontend
 * r_k30.metal: buffers indexed with values read from memory (rk_idx, a permutation of the 4096 pixels), kept bounds-checked
 * by the frontend's own analysis as by the translator, each reached the way that asked the translator's module until
 * round 29: 64-bit values read (wide), stores (store), a pointer into one of two such buffers chosen by an if and an else
 * (choice: both kept, the descriptor chosen), an array of argument buffers indexed with data (argbuf: kept, and missed
 * by the frontend's candidates until this round, read at its address where the translator keeps it). The address class
 * (a pointer joined with null, which the translator cannot lower) has its cards in r_k26_release, r_k29_noracle and
 * r_k29_text, on the road only (the SPIR-V road has no module of it). Every access
 * lies inside its buffer or wholly past its end (0 read, store dropped), where both roads agree byte for byte. */
#define RK30_TAB 3000u    /* ulongs (wide), floats (store) */
#define RK30_OUT64 2500u  /* ulongs (store) */
static uint64_t rk30_pal(uint32_t i) { return (uint64_t)(i * 2654435761u) | (uint64_t)(i * 40503u + 7u) << 40; }
static void
rk30_idx_buf(struct rrun *r)
{
   setup_quad(r);
   uint32_t idx[RW * RH];
   for (uint32_t p = 0; p < RW * RH; p++)
      idx[p] = rk_idx(p);
   r->fbuf[0] = rbuf(idx, sizeof idx);
}
static void
rk30w_setup(struct rrun *r)
{
   rk30_idx_buf(r);
   r->fbuf[1] = rbuf(NULL, RK30_TAB * 8);
   uint64_t *t = r->fbuf[1].contents;
   for (uint32_t i = 0; i < RK30_TAB; i++)
      t[i] = rk30_pal(i);
}
static bool
rk30w_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const uint32_t k = rk_idx(py * RW + px);
         const uint64_t v = k < RK30_TAB ? rk30_pal(k) : 0;   /* past the end: 0, the whole value */
         const float want[4] = { (float)(uint32_t)(v & 0xffffffu), (float)(uint32_t)(v >> 40), (float)k, 1 };
         if (!rwant(r, 0, px, py, want, 4, 0))
            return false;
      }
   return true;
}
static void
rk30s_setup(struct rrun *r)
{
   rk30_idx_buf(r);
   r->fbuf[1] = rbuf(NULL, RK30_TAB * 4);
   memset(r->fbuf[1].contents, 0xab, RK30_TAB * 4);
   r->fbuf[2] = rbuf(NULL, RK30_OUT64 * 8);
   memset(r->fbuf[2].contents, 0xab, RK30_OUT64 * 8);
}
static bool
rk30s_check(struct rrun *r)
{
   static uint32_t pix[RW * RH];   /* the pixel that writes element k */
   for (uint32_t p = 0; p < RW * RH; p++)
      pix[rk_idx(p)] = p;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const uint32_t p = py * RW + px;
         const float want[4] = { (float)rk_idx(p), (float)p, 0, 1 };
         if (!rwant(r, 0, px, py, want, 4, 0))
            return false;
      }
   const float *of = r->fbuf[1].contents;
   for (uint32_t k = 0; k < RK30_TAB; k++)
      if (of[k] != (float)pix[k] * 0.5f) {
         snprintf(r->why, sizeof r->why, "float element %u: %.9g, want %.9g", k, of[k], (float)pix[k] * 0.5f);
         return false;
      }
   const uint64_t *ol = r->fbuf[2].contents;
   for (uint32_t k = 0; k < RK30_OUT64; k++) {
      const uint64_t want = (uint64_t)pix[k] * 0x100000001ull ^ 0x0123456789abcdefull;
      if (ol[k] != want) {
         snprintf(r->why, sizeof r->why, "ulong element %u: %#llx, want %#llx", k, (unsigned long long)ol[k],
                  (unsigned long long)want);
         return false;
      }
   }
   return true;
}
static float rk30_tab[2][1025][4];
static void
rk30a_setup(struct rrun *r)
{
   rk30_idx_buf(r);
   for (unsigned t = 0; t < 2; t++)
      for (unsigned i = 0; i < 1025; i++)
         for (unsigned c = 0; c < 4; c++)
            rk30_tab[t][i][c] = (float)((i * 7u + c * 3u + t * 11u) % 64u) * 0.125f;
   r->fbuf[1] = rbuf(rk30_tab[0], sizeof rk30_tab[0]);
   r->fbuf[2] = rbuf(rk30_tab[1], sizeof rk30_tab[1]);
}
static bool
rk30a_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const uint32_t k = rk_idx(py * RW + px) & 1023u, e = (k & 1u) ? k : k ^ 5u;
         const float (*t)[4] = rk30_tab[(k & 1u) ? 0 : 1];
         float want[4];
         for (unsigned c = 0; c < 4; c++)
            want[c] = t[e][c] * (float)((k & 3u) + 1u) + t[e + 1][c];
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}
static float rk30_data[4][16][4], rk30_scale[4];
static void
rk30b_setup(struct rrun *r)
{
   rk30_idx_buf(r);
   struct { uint64_t data; float scale; uint32_t pad; } args[4];
   _Static_assert(sizeof args[0] == 16, "the shader's K30Arg: a pointer and a float, 16 bytes");
   for (unsigned i = 0; i < 4; i++) {
      for (unsigned e = 0; e < 16; e++)
         for (unsigned c = 0; c < 4; c++)
            rk30_data[i][e][c] = (float)((i * 5u + e * 3u + c) % 32u) * 0.25f;
      rk30_scale[i] = 0.5f * (float)(i + 1);
      r->fbuf[4 + i] = rbuf(rk30_data[i], sizeof rk30_data[i]);
      args[i].data = rab_faddr(r, 4 + i, 0);
      args[i].scale = rk30_scale[i];
      args[i].pad = 0;
   }
   r->fbuf[3] = rbuf(args, sizeof args);
}
static bool
rk30b_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const uint32_t k = rk_idx(py * RW + px);
         float want[4];
         for (unsigned c = 0; c < 4; c++)
            want[c] = rk30_data[k & 3u][k & 15u][c] * rk30_scale[k & 3u];
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}

/* ---- r_oob_misaligned (rounds 10, 11): a kept descriptor bound at offset 4 ---------------------------------------- */

/* the write dummy's kernel (r_dummy.metal rdw_k), dispatched before each draw of the test with nothing bound: it writes
 * through a device buffer's address and a written texture_buffer that are not there */
static void
rdummy_pre(struct rrun *r)
{
   NSError *e = nil;
   id<MTLFunction> kf = [r->lib newFunctionWithName:@"rdw_k"];
   r->pre_cps = kf ? [dev newComputePipelineStateWithFunction:kf error:&e] : nil;
   [kf release];
   r->pre_threads = 16;   /* 256 bytes through the buffer, 16 texels */
   if (!r->pre_cps)
      snprintf(r->pre, sizeof r->pre, "no pipeline of the kernel rdw_k: %s", e.localizedDescription.UTF8String ?: "?");
}

static void
romis_setup(struct rrun *r)
{
   rob_setup(r);
   /* the palette from 4 bytes into its buffer, as setFragmentBuffer:offset:4 binds it, and read there as Metal reads it:
    * the device's storage-buffer offsets are 4-byte aligned (NVK's nvk_ssbo_align_4b for the plugin) */
   r->fbuf_off[0] = 4;
   rdummy_pre(r);
}

/* entry e from byte 4 + 16 e of the buffer: Metal's palette at offset 4. The descriptor's range is the buffer's last
 * ROB_PAL * 16 - 4 bytes, and each 32-bit component is bounds-checked: the last entry's fourth component lies past it (0),
 * as do the entries past the end and those whose 32-bit byte offset wraps past 4 GiB onto one past it (rob_entry) */
static bool
romis_check(struct rrun *r)
{
   if (r->pre[0]) {
      snprintf(r->why, sizeof r->why, "%s", r->pre);
      return false;
   }
   const uint32_t *idx = r->fbuf[3].contents;
   const uint8_t *base = (const uint8_t *)r->fbuf[0].contents;
   const size_t len = ROB_PAL * 16, off = 4;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const int e = rob_entry(idx[py * RW + px]);
         float want[4] = { 0, 0, 0, 0 };
         for (unsigned c = 0; e >= 0 && c < 4; c++) {
            const size_t at = off + (size_t)e * 16 + c * 4;
            if (at + 4 <= len)
               memcpy(&want[c], base + at, 4);
         }
         if (!rwant(r, 0, px, py, want, 4, 0))
            return false;
      }
   return true;
}

/* ---- r_dummy_rw (round 11): bindings nothing is bound at, after a kernel wrote through such bindings --------------- */

static void
rdrw_setup(struct rrun *r)
{
   setup_quad(r);
   uint32_t idx[RW * RH];
   for (unsigned i = 0; i < RW * RH; i++)
      idx[i] = i % 16;   /* within what rdw_k wrote */
   r->fbuf[0] = rbuf(idx, sizeof idx);
   rdummy_pre(r);
}

/* a device buffer the translator keeps a bounds-checked descriptor, and a texture_buffer, both unbound: 0 on both roads
 * (a null descriptor; the zero dummy's texel view), whatever the kernel before the draw wrote through its unbound ones */
static bool
rdrw_check(struct rrun *r)
{
   if (r->pre[0]) {
      snprintf(r->why, sizeof r->why, "%s", r->pre);
      return false;
   }
   const float zero[4] = { 0, 0, 0, 0 };
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++)
         if (!rwant(r, 0, px, py, zero, 4, 0))
            return snprintf(r->why + strlen(r->why), sizeof r->why - strlen(r->why), " (an unbound binding read what a write "
                            "through another one left)"), false;
   return true;
}

/* ---- r_tile (round 11): a tile function, its compute kernel on the road ------------------------------------------- */

static void
rtile_setup(struct rrun *r)
{
   setup_quad(r);
   NSError *e = nil;
   MTLTileRenderPipelineDescriptor *td = [MTLTileRenderPipelineDescriptor new];
   id<MTLFunction> kf = [r->lib newFunctionWithName:@"rt_tile"];
   td.tileFunction = kf;
   td.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
   td.colorAttachments[1].pixelFormat = MTLPixelFormatR32Float;
   td.colorAttachments[2].pixelFormat = MTLPixelFormatBGRA8Unorm;
   td.threadgroupSizeMatchesTileSize = YES;
   r->tile_ps = kf ? [dev newRenderPipelineStateWithTileDescriptor:td options:MTLPipelineOptionNone reflection:nil error:&e] : nil;
   [kf release];
   [td release];
   r->tile_g = 2.0f;
   if (!r->tile_ps)
      snprintf(r->pre, sizeof r->pre, "no tile pipeline of rt_tile: %s", e.localizedDescription.UTF8String ?: "?");
}

/* r_tile_ms (round 12): the multisampled tile function and its tile pipeline for 4 samples are made (not dispatched) */
static void
rtms_setup(struct rrun *r)
{
   setup_quad(r);
   NSError *e = nil;
   id<MTLFunction> kf = [r->lib newFunctionWithName:@"rtm_tile"];
   if (!kf) {
      snprintf(r->pre, sizeof r->pre, "newFunctionWithName: rtm_tile gave nothing");
      return;
   }
   MTLTileRenderPipelineDescriptor *td = [MTLTileRenderPipelineDescriptor new];
   td.tileFunction = kf;
   td.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
   td.rasterSampleCount = 4;
   td.threadgroupSizeMatchesTileSize = YES;
   id<MTLRenderPipelineState> tp = [dev newRenderPipelineStateWithTileDescriptor:td options:MTLPipelineOptionNone reflection:nil error:&e];
   if (!tp)
      snprintf(r->pre, sizeof r->pre, "no 4-sample tile pipeline of rtm_tile: %s", e.localizedDescription.UTF8String ?: "?");
   [tp release];
   [td release];
   [kf release];
}

static int rtile_road(struct rrun *r);
static const char *rtile_spirv(struct rrun *r);

/* r_tile_ms_dispatch (round 13): the multisampled tile function over a 4-sample pass, each sample's red plus s / 8, the
 * attachment resolved: its kernel is the translator's tile rewrite, read_write texture2d_ms attachments by sample */
static void
rtmd_setup(struct rrun *r)
{
   setup_quad(r);
   NSError *e = nil;
   id<MTLFunction> kf = [r->lib newFunctionWithName:@"rtm_tile"];
   MTLTileRenderPipelineDescriptor *td = [MTLTileRenderPipelineDescriptor new];
   td.tileFunction = kf;
   td.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
   td.rasterSampleCount = 4;
   td.threadgroupSizeMatchesTileSize = YES;
   r->tile_ps = kf ? [dev newRenderPipelineStateWithTileDescriptor:td options:MTLPipelineOptionNone reflection:nil error:&e] : nil;
   [kf release];
   [td release];
   if (!r->tile_ps)
      snprintf(r->pre, sizeof r->pre, "no 4-sample tile pipeline of rtm_tile: %s", e.localizedDescription.UTF8String ?: "?");
}

static bool
rtmd_check(struct rrun *r)
{
   if (r->pre[0]) {
      snprintf(r->why, sizeof r->why, "%s", r->pre);
      return false;
   }
   const int road = rtile_road(r);
   const bool road_on = !(getenv("NVMTL_AIR_NIR") && !strcmp(getenv("NVMTL_AIR_NIR"), "0"));
   if (road < 0)
      return snprintf(r->why, sizeof r->why, "the tile pipeline holds no compute pipeline"), false;
   if (road_on && road != 1)
      return snprintf(r->why, sizeof r->why, "the tile function's compute kernel took the SPIR-V road, which it must not with the "
                      "road on"), false;
   const char *made = rtile_spirv(r);
   if (made)
      return snprintf(r->why, sizeof r->why, "%s (PLUGIN_RUN_NO_SPIRV=1)", made), false;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const __fp16 hx = (__fp16)((px + 0.5f) / 64.0f), hy = (__fp16)((py + 0.5f) / 64.0f);
         float sum = 0;
         for (unsigned s = 0; s < 4; s++)
            sum += (float)(__fp16)((float)hx + (float)(__fp16)(s * 0.125f));
         const float want[4] = { sum / 4.0f, (float)hy, 0.25f, 1 };
         if (!rwant(r, 0, px, py, want, 4, 1e-3f))
            return false;
      }
   return true;
}

static bool
rtms_check(struct rrun *r)
{
   if (r->pre[0]) {
      snprintf(r->why, sizeof r->why, "%s", r->pre);
      return false;
   }
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float want[4] = { (px + 0.5f) / 64.0f, (py + 0.5f) / 64.0f, 0.25f, 1 };
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}

/* the road each compute pipeline the plugin made of the tile function took (its pipelines by tile size, _tileCps):
 * 1 when all took the road, 0 when one did not, -1 when there is none */
static int
rtile_road(struct rrun *r)
{
   Class c = objc_getClass("NVMTLRenderPipelineState");
   Ivar iv = c ? class_getInstanceVariable(c, "_tileCps") : NULL;
   NSDictionary *cps = iv && r->tile_ps ? object_getIvar(plugin_object(r->tile_ps), iv) : nil;
   int road = -1;
   for (id k in cps) {
      id p = cps[k];
      if (p == [NSNull null])
         continue;
      const int one = road_ivar ? *((const uint8_t *)(__bridge void *)p + ivar_getOffset(road_ivar)) : 0;
      road = road < 0 ? one : (road && one);
   }
   return road;
}

/* round 19: with PLUGIN_RUN_NO_SPIRV=1 and the road on, no SPIR-V of the tile function (newFunctionWithName: gave the
 * frontend's reflection) nor of any compute pipeline's kernel (the plugin's own tile rewrite, on the road): the
 * translator never ran for the tile pipeline. NULL, or why not */
static const char *
rtile_spirv(struct rrun *r)
{
   if (!no_spirv_all() || (getenv("NVMTL_AIR_NIR") && !strcmp(getenv("NVMTL_AIR_NIR"), "0")))
      return NULL;
   Class c = objc_getClass("NVMTLRenderPipelineState"), fc = objc_getClass("NVMTLComputePipelineState");
   Ivar tf = c ? class_getInstanceVariable(c, "_tileFn") : NULL, iv = c ? class_getInstanceVariable(c, "_tileCps") : NULL;
   Ivar kf = fc ? class_getInstanceVariable(fc, "_function") : NULL;
   if (!tf || !iv || !kf || !r->tile_ps)
      return "the plugin's tile pipeline has no _tileFn, _tileCps or _function";
   const char *m = spirv_made(object_getIvar(plugin_object(r->tile_ps), tf));
   if (m)
      return "the tile function's SPIR-V was made: the translator ran for it at newFunctionWithName:";
   NSDictionary *cps = object_getIvar(plugin_object(r->tile_ps), iv);
   for (id k in cps) {
      id p = cps[k];
      if (p != [NSNull null] && (m = spirv_made(object_getIvar(p, kf))))
         return "a compute pipeline's kernel had its SPIR-V made: the translator ran for the tile rewrite";
   }
   return NULL;
}

/* every pixel: red doubled and the second attachment plus one, the rest as drawn, exactly; with the road on, every
 * compute pipeline of the tile function took it */
static bool
rtile_check(struct rrun *r)
{
   if (r->pre[0]) {
      snprintf(r->why, sizeof r->why, "%s", r->pre);
      return false;
   }
   const int road = rtile_road(r);
   const bool road_on = !(getenv("NVMTL_AIR_NIR") && !strcmp(getenv("NVMTL_AIR_NIR"), "0"));
   if (road < 0)
      return snprintf(r->why, sizeof r->why, "the tile pipeline holds no compute pipeline"), false;
   if (road_on && road != 1)
      return snprintf(r->why, sizeof r->why, "the tile function's compute kernel took the SPIR-V road, which it must not with the "
                      "road on"), false;
   const char *made = rtile_spirv(r);
   if (made)
      return snprintf(r->why, sizeof r->why, "%s (PLUGIN_RUN_NO_SPIRV=1)", made), false;
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float c[4] = { 2.0f * ((px + 0.5f) / 64.0f), (py + 0.5f) / 64.0f, 0.25f, 1.0f };
         const float d = (float)(py * 64u + px) + 1.0f, got = ((const float *)r->back[1].contents)[py * RW + px];   /* R32Float */
         if (!rwant(r, 0, px, py, c, 4, 0))
            return false;
         if (got != d)
            return snprintf(r->why, sizeof r->why, "attachment 1 pixel (%u,%u): %.7g, want %.7g (exact)", px, py, got, d), false;
         /* BGRA8Unorm: B, G, R, A in memory; red 1 - px / 255 */
         const uint8_t *e = (const uint8_t *)r->back[2].contents + ((size_t)py * RW + px) * 4;
         const uint8_t we[4] = { 128, (uint8_t)py, (uint8_t)(255 - px), 255 };
         if (memcmp(e, we, 4))
            return snprintf(r->why, sizeof r->why, "attachment 2 pixel (%u,%u): BGRA %u %u %u %u, want %u %u %u %u", px, py, e[0],
                            e[1], e[2], e[3], we[0], we[1], we[2], we[3]), false;
      }
   return true;
}

/* ---- r_kept_mixed, r_kept_guarded (round 11): the translator's other two forms of a kept buffer ------------------- */

#define RKM_PAL 3000u   /* structs of 24 bytes, the last 12 bytes short: element 2999's ulong straddles the end */
#define RKM_OUT 2500u   /* the same: element 2499's ulong straddles the end */
struct rkm { float f; uint32_t u; uint64_t l; float v[2]; };
_Static_assert(sizeof(struct rkm) == 24, "the shader's struct M");
static struct rkm rkm_pal(uint32_t i)
{
   return (struct rkm){ (float)(i * 3u + 1u), i * 7u + 5u, (uint64_t)(i * 11u + 3u) | (uint64_t)(i * 13u + 7u) << 40,
                        { (float)(i * 5u + 2u), (float)(i * 5u + 3u) } };
}

static void
rkm_setup(struct rrun *r)
{
   setup_quad(r);
   uint32_t idx[RW * RH];
   for (uint32_t p = 0; p < RW * RH; p++)
      idx[p] = rk_idx(p);
   r->fbuf[0] = rbuf(idx, sizeof idx);
   r->fbuf[1] = rbuf(NULL, RKM_PAL * 24 - 12);
   memset(r->fbuf[1].contents, 0x5a, RKM_PAL * 24 - 12);
   struct rkm *pal = r->fbuf[1].contents;
   for (uint32_t i = 0; i < RKM_PAL - 1; i++)
      pal[i] = rkm_pal(i);
   const struct rkm last = rkm_pal(RKM_PAL - 1);
   memcpy(&pal[RKM_PAL - 1], &last, 12);   /* f, u and the ulong's low word: what lies before the end */
   r->fbuf[2] = rbuf(NULL, RKM_OUT * 24 - 12);
   memset(r->fbuf[2].contents, 0xab, RKM_OUT * 24 - 12);
}

/* each member read and written as itself: in range its value, past the end 0 and dropped; element 2999's ulong, whose
 * low word lies before the end, is 0 (one 64-bit access, checked whole), as are its float2; element 2499's ulong store
 * is dropped whole */
static bool
rkm_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const uint32_t k = rk_idx(py * RW + px);
         struct rkm x = { 0 };
         if (k < RKM_PAL - 1)
            x = rkm_pal(k);
         else if (k == RKM_PAL - 1) {
            const struct rkm full = rkm_pal(k);
            x.f = full.f;
            x.u = full.u;
         }
         const float want[4] = { x.f, (float)x.u, (float)(uint32_t)(x.l & 0xffffffu), (float)(uint32_t)(x.l >> 40) + x.v[1] };
         if (!rwant(r, 0, px, py, want, 4, 0))
            return snprintf(r->why + strlen(r->why), sizeof r->why - strlen(r->why), " (element %u)", k), false;
      }
   const uint8_t *o = r->fbuf[2].contents;
   for (uint32_t k = 0; k < RKM_OUT; k++) {
      const struct rkm x = rkm_pal(k);   /* every k below 4096 is some pixel's, and every one below 2500 is in the palette */
      const float f = x.f * 2.0f;
      if (memcmp(o + k * 24, &f, 4)) {
         snprintf(r->why, sizeof r->why, "out element %u's float was not written as %.9g", k, f);
         return false;
      }
      uint64_t want = x.l ^ 0x0123456789abcdefull, have;
      if (k == RKM_OUT - 1)
         memset(&want, 0xab, 4);   /* only its low word is in the buffer, and it stays: the store is dropped whole */
      memcpy(&have, o + k * 24 + 8, k == RKM_OUT - 1 ? 4 : 8);
      if (k == RKM_OUT - 1 ? memcmp(&have, &want, 4) : have != want) {
         snprintf(r->why, sizeof r->why, "out element %u's ulong: %#llx, want %#llx%s", k, (unsigned long long)have,
                  (unsigned long long)want, k == RKM_OUT - 1 ? " (its low word: the straddling store split)" : "");
         return false;
      }
      for (unsigned b = 4; b < 8; b++)
         if (o[k * 24 + b] != 0xab)
            return snprintf(r->why, sizeof r->why, "out element %u's uint was written", k), false;
   }
   return true;
}

#define RKG_WORDS 3001u   /* the float buffer: 12004 bytes */
/* the index each pixel reads: even ones up to 500 (in range; 500's float2 straddles the end), ones past the end, and
 * odd ones past 4 GiB (0x40000000 + j: the raw form's guard drops their stores, where a 32-bit offset would wrap onto
 * the odd floats and uints, and onto the float2s between the even ones') */
static uint32_t rkg_idx(uint32_t p)
{
   return p % 4 == 0 ? 0x40000000u + 2u * (p % 250u) + 1u : p % 4 == 1 ? RKG_WORDS + p : 2u * (p % 251u);
}

static void
rkg_setup(struct rrun *r)
{
   setup_quad(r);
   uint32_t idx[RW * RH];
   for (uint32_t p = 0; p < RW * RH; p++)
      idx[p] = rkg_idx(p);
   r->fbuf[0] = rbuf(idx, sizeof idx);
   r->fbuf[1] = rbuf(NULL, RKG_WORDS * 4);
   memset(r->fbuf[1].contents, 0xab, RKG_WORDS * 4);
}

/* for an even k up to 500: the float at word k, the uint 7 at word k + 600, the float2 at words 2k + 2000 and 2k + 2001
 * (k = 500's second word past the end); nothing else (the half-words read, words 1200 to 1599, keep 0xabab) */
static bool
rkg_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const uint32_t k = rkg_idx(py * RW + px);
         const float want[4] = { (float)(k & 255u), (float)(k >> 24), (float)0xababu, 1 };
         if (!rwant(r, 0, px, py, want, 4, 0))
            return false;
      }
   const uint32_t *o = r->fbuf[1].contents;
   for (uint32_t w = 0; w < RKG_WORDS; w++) {
      uint32_t want = 0xababababu;
      float f = 0;
      if (w <= 500 && w % 2 == 0)
         f = 1.5f, memcpy(&want, &f, 4);
      else if (w >= 600 && w <= 1100 && w % 2 == 0)
         want = 7;
      else if (w >= 2000 && (w - 2000) % 4 < 2 && (w - 2000) / 2 <= 500)
         f = (w - 2000) % 4 == 0 ? 2.5f : 3.5f, memcpy(&want, &f, 4);
      if (o[w] != want) {
         snprintf(r->why, sizeof r->why, "word %u: %#x, want %#x%s", w, o[w], want,
                  want == 0xababababu ? " (a store past 4 GiB wrapped, or one past the end landed)" : "");
         return false;
      }
   }
   return true;
}

/* ---- r_minlod (round 10): minimum-LOD clamps ---------------------------------------------------------------------- */

static float rml_level(unsigned m) { return 0.125f * (float)(m + 1); }   /* every texel of level m of the 64x64 texture */

static void
rml_setup(struct rrun *r)
{
   setup_quad(r);
   static const float k[3] = { 4.0f, 1.0f, 0.0f };   /* a clamp, a bias, a clamp of 0 */
   r->fbuf[0] = rbuf(k, sizeof k);
   MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR32Float width:64 height:64 mipmapped:YES];
   td.usage = MTLTextureUsageShaderRead;
   td.storageMode = MTLStorageModePrivate;
   r->ftex[0] = [dev newTextureWithDescriptor:td];
   size_t n = 0;
   for (unsigned m = 0; m < 7; m++)
      n += (size_t)(64u >> m) * (64u >> m);
   r->tstage[0] = rbuf(NULL, n * 4);
   float *f = r->tstage[0].contents;
   for (unsigned m = 0; m < 7; m++)
      for (size_t q = 0; q < (size_t)(64u >> m) * (64u >> m); q++)
         *f++ = rml_level(m);
   r->tw[0] = r->th[0] = 64;
   r->tbpp[0] = 4;
   r->tlevels[0] = 7;
   MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
   sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
   sd.mipFilter = MTLSamplerMipFilterNearest;
   sd.sAddressMode = sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
   sd.normalizedCoordinates = YES;
   r->fsamp[0] = [dev newSamplerStateWithDescriptor:sd];
   [sd release];
}

static bool
rml_check(struct rrun *r)
{
   const float want[4] = { rml_level(2), rml_level(4), rml_level(3), rml_level(0) };
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++)
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
   return true;
}

/* ---- r_dual (round 10): dual-source blending ---------------------------------------------------------------------- */

static void
rdual_pdesc(MTLRenderPipelineDescriptor *d)
{
   d.colorAttachments[0].blendingEnabled = YES;
   d.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorSource1Color;
   d.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSource1Color;
   d.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorSource1Alpha;
   d.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSource1Alpha;
}

static bool
rdual_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float u = px_u(px), w = px_w(py);
         const float c0[4] = { u, w, 0.5f, 1 }, c1[4] = { 0.25f, 0.5f, w, 0.75f };
         float want[4];
         for (unsigned c = 0; c < 4; c++)
            want[c] = c0[c] * c1[c] + clear_col[c] * (1 - c1[c]);
         if (!rwant(r, 0, px, py, want, 4, 1e-6f))
            return false;
      }
   return true;
}

static const struct rtess tq_int = { 2, 4, 1, MTLTessellationPartitionModeInteger, MTLWindingClockwise, 4.0f, 4, false, 1 };
static const struct rtess tq_pow2 = { 2, 4, 1, MTLTessellationPartitionModePow2, MTLWindingClockwise, 3.0f, 4, false, 1 };
static const struct rtess tq_fodd = { 2, 4, 1, MTLTessellationPartitionModeFractionalOdd, MTLWindingClockwise, 2.5f, 3, true, 1 };
static const struct rtess tq_feven = { 2, 4, 1, MTLTessellationPartitionModeFractionalEven, MTLWindingClockwise, 3.5f, 4, true, 1 };
static const struct rtess tq_ccw = { 2, 4, 1, MTLTessellationPartitionModeInteger, MTLWindingCounterClockwise, 4.0f, 4, false, -1 };
static const struct rtess tt_kern = { 3, 3, 2, MTLTessellationPartitionModeInteger, MTLWindingClockwise, 0.0f, 0, false, 1 };

/* r_mesh (round 20): two quads, the target's left and right halves, red and blue, from a mesh pipeline */
static void
rmesh_setup(struct rrun *r)
{
   const float quads[2][4] = { { -1.0f, -1.0f, 0.0f, 1.0f }, { 0.0f, -1.0f, 1.0f, 1.0f } };
   const uint16_t colors[2][4] = { { 0x3c00, 0, 0, 0x3c00 }, { 0, 0, 0x3c00, 0x3c00 } };   /* half4 (1,0,0,1), (0,0,1,1) */
   r->vbuf[0] = rbuf(quads, sizeof quads);
   r->vbuf[1] = rbuf(colors, sizeof colors);
}
static bool
rmesh_check(struct rrun *r)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const float want[4] = { px < RW / 2 ? 1.0f : 0.0f, 0.0f, px < RW / 2 ? 0.0f : 1.0f, 1.0f };
         if (!rwant(r, 0, px, py, want, 4, 0.0f))
            return false;
      }
   return true;
}
static const struct rmesh rmesh_direct = { NULL, 2, 4, false }, rmesh_ind = { NULL, 2, 4, true }, rmesh_obj = { "mq_obj", 1, 4, false };

/* r_mesh_fc (round 21): r_meshfc.metal's outputs gated by function constants, the lowering given the pipeline's
 * constants: with has_vcolor the vertex colour (red left, blue right), without it the primitive colour (the colour's
 * bgra: blue left, red right); alpha 0.5 from a vertex attribute in both; the clip distance and the layer disabled */
static const struct fcset fc_meshfc_on = { 3, { { 0, 1, { 1 } }, { 1, 1, { 0 } }, { 2, 1, { 0 } } } };
static const struct fcset fc_meshfc_off = { 3, { { 0, 1, { 0 } }, { 1, 1, { 0 } }, { 2, 1, { 0 } } } };
static bool
rmeshfc_check_side(struct rrun *r, bool red_left)
{
   for (unsigned py = 0; py < RH; py++)
      for (unsigned px = 0; px < RW; px++) {
         const bool red = (px < RW / 2) == red_left;
         const float want[4] = { red ? 1.0f : 0.0f, 0.0f, red ? 0.0f : 1.0f, 0.5f };
         if (!rwant(r, 0, px, py, want, 4, 0.0f))
            return false;
      }
   return true;
}
static bool rmeshfc_check(struct rrun *r) { return rmeshfc_check_side(r, true); }
static bool rmeshfc2_check(struct rrun *r) { return rmeshfc_check_side(r, false); }

static const struct rtest rtests[] = {
   { "r_stage_in", "r_stage_in", "rs_vs", "rs_fs", { F32, F32, F32, F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     rs_vdesc, rs_setup, rs_check, "1e-4" },
   { "r_instanced", "r_instanced", "ri_vs", "ri_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 3, 6, 8, 2, NULL,
     NULL, ri_setup, ri_check, "exact" },
   { "r_link", "r_link", "rl_vs", "rl_fs", { F32, F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, setup_quad, rl_check, "1e-4" },
   { "r_interp", "r_interp", "rp_vs", "rp_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 3, 1, 0, NULL,
     NULL, rp_setup, rp_check, "smooth and no_perspective 2e-3, flat exact" },
   { "r_texture", "r_texture", "rt_vs", "rt_fs", { F32, F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, rt_setup, rt_check, "nearest 1e-6, linear 1/128" },
   { "r_discard", "r_discard", "rd_vs", "rd_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, setup_quad, rd_check, "1e-6" },
   { "r_depth", "r_depth", "rz_vs", "rz_fs", { F32 }, MTLPixelFormatDepth32Float, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, setup_quad, rz_check, "1e-6" },
   { "r_nofrag", "r_nofrag", "rnf_vs", NULL, { NOC }, MTLPixelFormatDepth32Float, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, setup_quad, rnf_check, "1e-5; no fragment function, depth only (round 14)", .road = true },
   { "r_mrt", "r_mrt", "rm_vs", "rm_fs", { MTLPixelFormatRGBA8Unorm, MTLPixelFormatR32Float }, NOC, MTLPrimitiveTypeTriangle, 0, 6,
     1, 0, NULL, NULL, setup_quad, rm_check, "rgba8 1 LSB, r32float 1e-4 relative" },
   { "r_front", "r_front", "rf_vs", "rf_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, rf_setup, rf_check, "exact" },
   { "r_points", "r_points", "rpt_vs", "rpt_fs", { F32 }, NOC, MTLPrimitiveTypePoint, 0, 4, 1, 0, NULL,
     NULL, rpt_setup, rpt_check, "1e-5" },
   { "r_fc", "r_fc", "rfc_vs", "rfc_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_render,
     NULL, setup_quad, rfc_check, "1e-6" },
   { "r_buffers", "r_buffers", "rb_vs", "rb_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, rb_setup, rb_check, "exact" },
   { "r_a8", "r_a8", "ra8_vs", "ra8_fs", { MTLPixelFormatA8Unorm, F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0,
     NULL, NULL, setup_quad, ra8_check, "1/255; an A8Unorm attachment beside an RGBA32Float one (round 13)", .road = true },
   { "r_stencil", "r_stencil", "rst_vs", "rst_fs", { F32 }, MTLPixelFormatDepth32Float_Stencil8, MTLPrimitiveTypeTriangle, 0, 6, 1, 0,
     NULL, NULL, setup_quad, rst_check, "exact; a [[stencil]] export, emulated per bit on both roads (round 13)", .road = true,
     .stencil = true },
   { "r_gluni", "r_gluni", "rgu_vs", "rgu_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, rgu_setup, rgu_check, "1e-6; a GL program's uniform buffers read through the GL uniform-buffer variant (round 13)", .road = true,
     .variant_log = "uniform-cbuf: GL pipeline ready on the AIR-to-NIR road (vertex slot 1, 48 B; fragment slot 0, 64 B)",
     .needs_cbuf = true },
   { "r_vpidx", "r_vpidx", "rvp_vs", "rvp_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, setup_quad, rvp_check, "1e-6; a fragment's [[viewport_array_index]] (one viewport: 0) (round 13)", .road = true },
   { "r_mesh", "r_mesh", "mq_mesh", "mq_frag", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 0, 1, 0, NULL,
     NULL, rmesh_setup, rmesh_check, "exact; a mesh pipeline drawn with drawMeshThreadgroups (round 20)", .road = true, .mesh = &rmesh_direct },
   { "r_mesh_ind", "r_mesh", "mq_mesh", "mq_frag", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 0, 1, 0, NULL,
     NULL, rmesh_setup, rmesh_check, "exact; the same drawn with drawMeshThreadgroupsWithIndirectBuffer (round 20)", .road = true, .mesh = &rmesh_ind },
   { "r_mesh_obj", "r_mesh", "mq_mesho", "mq_frag", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 0, 1, 0, NULL,
     NULL, rmesh_setup, rmesh_check, "exact; an object stage's payload and mesh grid (round 20)", .road = true, .mesh = &rmesh_obj },
   { "r_mesh_inline", "r_meshin", "mi_mesh", "mi_frag", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 0, 1, 0, NULL,
     NULL, rmesh_setup, rmeshfc_check, "exact; a mesh function writing its outputs in its own body (the handle the driver's text spells captures(none)): each threadgroup its own block (round 21)",
     .road = true, .mesh = &rmesh_direct },
   { "r_mesh_inline_ind", "r_meshin", "mi_mesh", "mi_frag", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 0, 1, 0, NULL,
     NULL, rmesh_setup, rmeshfc_check, "exact; the same drawn with an indirect buffer (round 20's lowering wrote over the draw's header) (round 21)",
     .road = true, .mesh = &rmesh_ind },
   { "r_mesh_fc", "r_meshfc", "mf_mesh", "mf_frag", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 0, 1, 0, &fc_meshfc_on,
     NULL, rmesh_setup, rmeshfc_check, "exact; mesh outputs gated by function constants: the vertex colour on, the primitive colour, clip distance and layer off (round 21)",
     .fc_both = true, .road = true, .mesh = &rmesh_direct },
   { "r_mesh_fc2", "r_meshfc", "mf_mesh", "mf_frag", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 0, 1, 0, &fc_meshfc_off,
     NULL, rmesh_setup, rmeshfc2_check, "exact; the same with the vertex colour off: the primitive colour (a constant the static initializer derives) on (round 21)",
     .fc_both = true, .road = true, .mesh = &rmesh_direct },
   { "r_mesh_fc_ind", "r_meshfc", "mf_mesh", "mf_frag", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 0, 1, 0, &fc_meshfc_on,
     NULL, rmesh_setup, rmeshfc_check, "exact; r_mesh_fc drawn with an indirect buffer (round 21)",
     .fc_both = true, .road = true, .mesh = &rmesh_ind },
   { "r_amp", "r_amp", "ramp_vs", "ramp_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, setup_quad, ramp_check, "1e-6; [[amplification_id]] and [[amplification_count]] of a pipeline not amplified: 0 and 1, as the translator reads them (round 13)",
     .road = true },
   { "r_amp_off", "r_amp", "ramp_vs", "ramp_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, setup_quad, ramp_check, "1e-6; r_amp with maxVertexAmplificationCount 2 while the plugin does not amplify (NVMTL_VERTEX_AMPLIFICATION unset): 0 and 1, on the road (round 14)",
     .road = true, .pdesc = ramp2_pdesc },
   { "r_amp_mv", "r_ampmv", "rampmv_vs", "rampmv_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, setup_quad, rampmv_check, "exact; amplified into 2 views of a 2-layer target (multiview, "
     "NVMTL_VERTEX_AMPLIFICATION=1): the view index in both stages, the count 2, on the road since round 19",
     .road = true, .needs_env = "NVMTL_VERTEX_AMPLIFICATION", .views = 2 },
   { "r_amp_frac", "r_ampf", "rampf_vs", "rampf_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, setup_quad, rampf_check, "exact; amplified into 2 views: a fragment's adds of a constant with a fraction to the "
     "view index (its own and the vertex stage's, interpolated and flat) (round 21)",
     .road = true, .needs_env = "NVMTL_VERTEX_AMPLIFICATION", .views = 2 },
   { "r_nospace", "r_nospace", "rb_vs", "rb_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, rb_setup, rb_check, "exact; r_buffers without air.address_space in its metadata" },
   { "r_clip", "r_clip", "rc_vs", "rc_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, setup_quad, rc_check, "1e-4" },
   { "r_primid", "r_primid", "rq_vs", "rq_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, setup_quad, rq_check, "exact; until round 28 the frontend refused it and it took the SPIR-V road" },
   { "r_k29_primid", "r_primid", "rq_vs", "rq_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, setup_quad, rq_check, "exact; round 29: [[primitive_id]] of a fragment on the road, the system value "
     "spirv_to_nir makes of the translator's PrimitiveId (an NVK before round 29 refuses it: the SPIR-V road)", .road = true },
   { "r_k29_a8", "r_a8", "ra8_vs", "ra8_fs", { MTLPixelFormatA8Unorm, F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0,
     NULL, NULL, setup_quad, ra8_check, "1/255; round 29: r_a8 with the translator never asked (NVMTL_AIR_NIR_NO_TRANSLATOR=1): the road writes the "
     "A8 target itself, and the translator's A8-target variant is made for the SPIR-V road only (before round 29 the "
     "plugin made it first for every A8 pipeline, so this pipeline was refused)", .road = true,
     .needs_env = "NVMTL_AIR_NIR_NO_TRANSLATOR" },
   { "r_argpixel", "r_argpixel", "rap_vs", "rap_fs", { F32, F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL,
     NULL, rap_setup, rt_check, "nearest 1e-6, linear 1/128" },
   { "r_fcout", "r_fcout", "rfo_vs", "rfo_fs", { F32, F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_fcout,
     NULL, setup_quad, rfo_check, "1e-4; attachment 0 keeps its clear colour", false, true },
   { "r_fcin", "r_fcin", "rfi_vs", "rfi_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_fcin,
     rfi_vdesc, rfi_setup, rfi_check, "1e-4", false, true },
   { "r_fcin_missing", "r_fcin", "rfi_vs", "rfi_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_fcin_missing,
     rfi_vdesc, rfi_setup, rfi_missing_check, "1e-4; a constant guarding a stage input not given: read as 0, as the "
     "translator reads it, on both roads since round 12", false, true, NULL, NULL, NULL, true },
   { "r_fcopt", "r_fcopt", "rfop_vs", "rfop_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_fcopt,
     rfi_vdesc, rfi_setup, rfop_check, "1e-4; an optional constant never given, read straight, through "
     "is_function_constant_defined and in a computed predicate of a stage input (round 12)", false, true, NULL, NULL, NULL, true },
   { "r_fcopt_gen", "r_fcopt", "rfop_vs", "rfop_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_fcopt_gen,
     rfi_vdesc, rfi_setup, rfi_check, "1e-4; r_fcopt with the computed predicate true: the attribute and its varying "
     "exist (round 12)", false, true, NULL, NULL, NULL, true },
   { "r_rleblit", "r_rleblit", "rbl_vs", "rbl_fs", { MTLPixelFormatBGRA8Unorm, MTLPixelFormatBGRA8Unorm }, NOC,
     MTLPrimitiveTypeTriangleStrip, 0, 4, 3, 0, NULL, NULL, rbl_setup, rbl_check,
     "bgra8 1 LSB; CoreAnimation's buffer-to-image blit, a fragment byte read at buffer(9)" },
   { "r_qcblit", "qc_blit", "buffer_image_blit_vert_lpf", "buffer_image_blit_frag_lpf", { MTLPixelFormatBGRA8Unorm,
     MTLPixelFormatBGRA8Unorm }, NOC, MTLPrimitiveTypeTriangleStrip, 0, 4, 3, 0, NULL, NULL, rbl_setup, rbl_check,
     "bgra8 1 LSB; r_rleblit with QuartzCore's own two functions (PLUGIN_RUN_EXTRA_AIR names a folder with qc_blit.metallib)" },
   { "r_rleblit8", "r_rleblit", "rbl_vs", "rbl_fs", { MTLPixelFormatR8Unorm }, NOC, MTLPrimitiveTypeTriangleStrip, 0, 4, 3, 0,
     NULL, NULL, rbl_setup, rbl8_check, "r8 1 LSB; r_rleblit into one R8 target, its color(1) without an attachment" },
   { "r_qcblit8", "qc_blit", "buffer_image_blit_vert_lpf", "buffer_image_blit_frag_lpf", { MTLPixelFormatR8Unorm }, NOC,
     MTLPrimitiveTypeTriangleStrip, 0, 4, 3, 0, NULL, NULL, rbl_setup, rbl8_check,
     "r8 1 LSB; r_qcblit into one R8 target, its color(1) without an attachment" },
   { "r_qcblit8m", "qc_blit", "buffer_image_blit_vert_lpf", "buffer_image_blit_frag_lpf", { MTLPixelFormatR8Unorm }, NOC,
     MTLPrimitiveTypeTriangleStrip, 0, 4, 3, 0, NULL, NULL, rbl_setup_managed, rbl8_check,
     "r8 1 LSB; r_qcblit8 with its buffers managed (didModifyRange), as CoreAnimation keeps them" },
   { "r_rleblit_nan", "r_rleblit", "rbl_vs", "rbl_fs", { MTLPixelFormatR8Unorm }, NOC, MTLPrimitiveTypeTriangleStrip, 0, 4, 3, 0,
     NULL, NULL, rbl_nan_setup, rbl_nan_check,
     "r8 1 LSB; a NaN index reads byte 0 (before 3.0.24 the road read 2 GiB below the buffer: Terminal's Xid 31)" },
   { "r_rleblit_helpers", "r_rleblit", "rbl_vs", "rbl_fs", { MTLPixelFormatR8Unorm }, NOC, MTLPrimitiveTypeTriangleStrip, 0, 4,
     2, 0, NULL, NULL, rbh_setup, rbh_check,
     "r8 1 LSB; helper lanes above a rect at the start of its buffer, rows 256 MB apart, read before it unless they return" },
   { "r_qcblit_helpers", "qc_blit", "buffer_image_blit_vert_lpf", "buffer_image_blit_frag_lpf", { MTLPixelFormatR8Unorm }, NOC,
     MTLPrimitiveTypeTriangleStrip, 0, 4, 2, 0, NULL, NULL, rbh_setup, rbh_check,
     "r8 1 LSB; r_rleblit_helpers with QuartzCore's own two functions (Terminal's GPU fault on 3.0.25)" },
   { "r_oob", "r_oob", "ro_vs", "ro_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rob_setup, rob_check,
     "exact; a read past the end gives 0, one past 4 GiB wraps its 32-bit offset (the translator's bounds-checked "
     "descriptor, on both roads)" },
   { "r_oob_nospace", "r_oob_nospace", "ro_vs", "ro_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rob_setup,
     rob_check, "exact; r_oob without air.address_space in its metadata" },
   { "r_pixfrag", "r_pixfrag", "rpf_vs", "rpf_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rpf_setup, rpf_check,
     "2e-6; the hardware filter's sample at level(0) 0.035 (8-bit weights); the implicit-level ones the translator's fetch "
     "emulation" },
   { "r_bsearch", "r_bsearch", "rbs_vs", "rbs_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rbs_setup, rbs_check,
     "exact; a phi and a select of pointers into a bounds-checked buffer, the bound past its end reading 0" },
   { "r_oob2", "r_oob2", "ro2_vs", "ro2_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rob2_setup, rob2_check,
     "exact; a vertex function's buffer past its end, 8- and 16-bit elements at a buffer's tail (the 4-byte rounding "
     "not compared), offsets past 4 GiB" },
   { "r_fetch", "r_fetch", "rff_vs", "rff_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 2, 0, NULL, NULL, setup_quad, rff_check,
     "1e-6; [[color(0)]] read, two instances (the second reads the first's); NVMTL_NO_FBFETCH=1: zeros read; with "
     "NVMTL_FETCH_COPY=1 too, the copies (on the road since round 19)", .road = true },
   { "r_fetch_mrt", "r_fetch", "rff_vs", "rfm_fs", { MTLPixelFormatRGBA8Unorm, MTLPixelFormatR32Float, MTLPixelFormatR32Uint }, NOC,
     MTLPrimitiveTypeTriangle, 0, 6, 2, 0, NULL, NULL, setup_quad, rfm_check,
     "rgba8 2 LSB, r32float 1e-5, r32uint exact; color(0..2) read as half4, float, uint", .road = true },
   { "r_fetch_noatt", "r_fetch", "rff_vs", "rfn_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, setup_quad, rfn_check,
     "1e-6; color(1) read with no attachment 1: the dummy image's zeros", .road = true },
   { "r_handlechoice", "r_handlechoice", "rhc_vs", "rhc_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rhc_setup,
     rhc_check, "1/128; textures and samplers chosen through a switch on a known value (built with -O0)", false, false, NULL, NULL,
     "the translator does not take the -O0 module (a texture operand from a local object it does not forward)" },
   { "r_linkpix", "r_linkpix", "rlp_vs", "rlp_fs", { F32, F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rap_setup,
     rt_check, "nearest 1e-6, linear 1/128; r_argpixel's samples, the nearest one in a linked visible function: the draw's "
     "pixel-sampler variant of linked stages (round 13)", false, false, "r_linkpix_fx", "rlp_fx",
     .variant_log = "render pixel sampler variant built on the AIR-to-NIR road: rlp_vs / rlp_fs" },
   { "r_linksamp", "r_linksamp", "rls_vs", "rls_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rt_setup, rls_check,
     "exact; the fragment's constexpr sampler (nearest, clamp_to_zero) and a linked visible function's (nearest, repeat), "
     "both @__air_sampler_state in their modules", false, false, "r_linksamp_fx", "rls_fx" },
   { "r_linkctor", "r_linkctor", "rlc_vs", "rlc_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_linkctor, NULL, setup_quad,
     rlc_check, "1e-5; a linked visible function whose module runs its own static initializer: the linked text gives "
     "@llvm.global_ctors twice, differently, and both initializers run (round 15)", false, false, "r_linkctor_fx", "rlc_fx",
     .road = true },
   { "r_k31_link", "r_k31", "rk31l_vs", "rk31l_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk31l_setup,
     rk31l_check, "exact; a buffer handed only to a linked visible function that does not read it, the effect keeping its "
     "texture in a local object: RenderBox's custom effect fragment's shape, whose reflection 3.0.53 asked the translator "
     "for (round 31)", false, false, "r_k31_fx", "rk31l_fx", .road = true },
   { "r_k31_linkmd", "r_k31", "rk31l_vs", "rk31l_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk31l_setup,
     rk31l_check, "exact; r_k31_link with its effect built as Metal builds it: the linked text names metadata nodes of the "
     "effect's module (!tbaa) that it does not define, which LLVM's parser refused (the SPIR-V road) before round 31",
     false, false, "r_k31md_fx", "rk31l_fx", .road = true },
   { "r_k31_choice", "r_k31", "rk31l_vs", "rk31c_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rhc_setup,
     rk31c_check, "exact; two textures kept in a linked effect's local array of layers, sampled at a run-time index: the "
     "road read the index's element as a handle word (heap slot 0, a wrong texture with no refusal) before round 31",
     false, false, "r_k31c_fx", "rk31c_fx", .road = true },
   { "r_k16", "r_k16", "rk16_vs", "rk16_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk16_setup,
     rk16_check, "1e-6; a vertex helper's buffer read at an index of [[vertex_id]] and [[instance_id]], a fragment's byte "
     "read at an index of [[position]] through floor, min and a conversion: the translator keeps neither, and with "
     "round 16's part 1 the road says so itself (no SPIR-V made: PLUGIN_RUN_NO_SPIRV=1)", false, false, NULL, NULL,
     .road = true },
   { "r_k16b", "r_k16b", "rk16b_vs", "rk16b_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk16b_setup,
     rk16b_check, "1e-5; a constant block read at a self loop's counter, a device byte buffer read inside an if at an "
     "index of [[position]]: the translator keeps neither, and with round 16's part 2 the road says so itself (no SPIR-V "
     "made: PLUGIN_RUN_NO_SPIRV=1)", false, false, NULL, NULL, .road = true },
   { "r_k16c", "r_k16c", "rk16c_vs", "rk16c_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk16c_setup,
     rk16c_check, "1e-6 (exact sums); a constant buffer read in a do-while loop's inner self loop at an index of both "
     "counters (SceneKit's loop shape): the translator keeps no descriptor, and with round 16's part 3 the road says so "
     "itself (no SPIR-V made: PLUGIN_RUN_NO_SPIRV=1)", false, false, NULL, NULL, .road = true },
   { "r_k16d", "r_k16d", "rk16d_vs", "rk16d_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk16d_setup,
     rk16d_check, "1e-6 (exact sums); a constant buffer read in an inner loop whose header is a selection, two selections "
     "merging at its latch, after three nested ifs merging at one block (SceneKit's 17-block shape): the translator keeps "
     "no descriptor, and with round 16's part 4 the road says so itself (no SPIR-V made: PLUGIN_RUN_NO_SPIRV=1)", false,
     false, NULL, NULL, .road = true },
   { "r_k17", "r_k17", "rk17_vs", "rk17_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk17_setup,
     rk17_check, "1e-6 (exact sums); SceneKit's 37-block shape: a kept switch, a switch lowered to a ladder whose cases "
     "hold self loops (one exiting into another), a self loop in an if exiting into its merge's phi, reading an index "
     "buffer (not kept) and a constant float buffer at twice the index read (kept, read past its end: 0): with round 17's "
     "part 5 the road says so itself (no SPIR-V made: PLUGIN_RUN_NO_SPIRV=1)", false, false, NULL, NULL, .road = true },
   { "r_k17b", "r_k17b", "rk17b_vs", "rk17b_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk17b_setup,
     rk17b_check, "1e-5; a helper with branches and a loop (not inlined by Apple's compiler) called from the entry's "
     "last block, the entry reading a constant buffer at a self loop's counter: the translator plans the helper as it "
     "plans the entry and splices it (inline_multiblock), and with round 17's part 6 the road says so itself (no SPIR-V "
     "made: PLUGIN_RUN_NO_SPIRV=1)", false, false, NULL, NULL, .road = true },
   { "r_k17c", "r_k17c", "rk17c_vs", "rk17c_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk17c_setup,
     rk17c_check, "1e-6 (exact sums); loops of a run-time count, each entered from its guard's branch (in the entry, "
     "reading a constant buffer at its counter, and in a helper with branches): the translator keeps no descriptor, and "
     "with round 17's part 7 the road says so itself (no SPIR-V made: PLUGIN_RUN_NO_SPIRV=1)", false, false, NULL, NULL,
     .road = true },
   { "r_k17e", "r_k17e", "rk17e_vs", "rk17e_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk17e_setup,
     rk17e_check, "1e-5; `if (a && b) X else Y`, Y shared by both tests (the second reads a device buffer at the pixel's "
     "row): the translator clones Y for the inner test (privatize_deep_shared_continuations) and keeps no descriptor of "
     "the constant buffer X reads at a self loop's counter, and with round 17's part 8 the road says so itself (no SPIR-V "
     "made: PLUGIN_RUN_NO_SPIRV=1)", false, false, NULL, NULL, .road = true },
   { "r_k18", "r_k18", "rk18_vs", "rk18_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_k18a, NULL,
     rk18_setup, rk18_check_a, "1e-6 (exact sums); function constants with branches (rk18_twice true, rk18_pick 2): the "
     "translator folds the load of the pick's global to its literal (an index that is no load), the branch to its arm "
     "and unwraps the argument the constant gates, keeping no descriptor, and with round 18's part 1 the road reads the "
     "module as folded and says so itself (no SPIR-V made: PLUGIN_RUN_NO_SPIRV=1)", false, false, NULL, NULL, .road = true },
   { "r_k18b", "r_k18", "rk18_vs", "rk18_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_k18b, NULL,
     rk18_setup, rk18_check_b, "1e-6 (exact sums); r_k18 with rk18_twice false (the arm's two blocks dropped, the argument "
     "it gates disabled) and rk18_pick 5: decided by the road as by the translator (no SPIR-V made: "
     "PLUGIN_RUN_NO_SPIRV=1)", false, false, NULL, NULL, .road = true },
   { "r_k21", "r_k21", "rk21_vs", "rk21_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_k21, NULL,
     rk21_setup, rk21_check, "1e-6 (exact sums); a buffer argument its constant disables, read through a helper, a select "
     "of two element pointers and loads in code the constants do not fold: the translator binds it a zero Private variable "
     "(its reads constants, no kept root), and with round 21's part C1 the road follows those uses and decides the "
     "constant buffer itself (no SPIR-V made: PLUGIN_RUN_NO_SPIRV=1)", false, false, NULL, NULL, .road = true },
   { "r_k21b", "r_k21b", "rk21b_vs", "rk21b_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_k21b, NULL,
     rk21b_setup, rk21b_check, "1e-5 (exact sums and products); a helper of plain values with a switch of 52 cases on a "
     "field the entry fills from a function constant, past the translator's plan budget (more than 128 blocks with the "
     "ladder: nothing of it is planned): the translator splices it and its fold leaves the one case, and with round 21's "
     "part C1b the road reads that fold itself and decides the entry's constant buffer (no SPIR-V made: "
     "PLUGIN_RUN_NO_SPIRV=1)", false, false, NULL, NULL, .road = true },
   { "r_k21c", "r_k21c", "rk21c_vs", "rk21c_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_k21c, NULL,
     rk21c_setup, rk21c_check, "1e-5 (sums and products); the helper past the plan's budget called through a helper with "
     "a selection, the switch's field passed on through that helper's parameter (the translator splices the middle "
     "helper, then the call its body brought), and a selection left after the switch on the buffer's values: with round "
     "21's part C1b on the Mac the road reads both and decides the entry's constant buffer (no SPIR-V made: "
     "PLUGIN_RUN_NO_SPIRV=1)", .road = true },
   { "r_k22a", "r_k22a", "rk22a_vs", "rk22a_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL,
     rk22a_setup, rk22a_check, "1e-5 (sums and a product); a helper whose switch covers every value of its selector, so "
     "Apple's compiler makes its default a block of `unreachable` alone (as RenderBox's gradient helpers): the translator "
     "plans it as any switch, its merge past the dead default, and with round 22's piece 1 the road reads that plan and "
     "decides the constant buffer (no SPIR-V made: PLUGIN_RUN_NO_SPIRV=1)", .road = true },
   { "r_k22b", "r_k22b", "rk22b_vs", "rk22b_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL,
     rk22b_setup, rk22b_check, "1e-5 (sums, a difference and a product); RenderBox's Gradient::value shape: a switch "
     "whose default is dead, its cases leaving through a block they share on the way to the return, one case returning "
     "early past it; the translator's plan clones the shared block for each case but the last "
     "(privatize_switch_case_continuations) and with round 22's piece 1 the road does the same and decides the constant "
     "buffer (no SPIR-V made: PLUGIN_RUN_NO_SPIRV=1)", .road = true },
   { "r_k22c", "r_k22c", "rk22c_vs", "rk22c_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_k22c, NULL,
     rk22c_setup, rk22c_check, "1e-6 (halves summed exactly); RenderBox's Gradient::color shape: a helper called in "
     "the block of a switch, a byte cursor walked through a constant buffer of stops by a stride the constants decide "
     "(a pointer phi), its exit read from the stops, a select of two arrays of a buffer the constants disable, and a "
     "switch sharing its merge with another switch side by side; the translator makes the buffer raw and its offsets "
     "no data (not kept), and with round 22's piece 1 the road reads the same and decides it (no SPIR-V made: "
     "PLUGIN_RUN_NO_SPIRV=1)", .road = true },
   { "r_k22d", "r_k22d", "rk22d_vs", "rk22d_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_k22d, NULL,
     rk22d_setup, rk22d_check, "1e-6 (halves); RenderBox's sample_stops_binary shape: a binary search over a device "
     "buffer of stops through byte cursors, a pointer phi taking a select of two cursors, the count from another "
     "buffer; the middle's offset is data, so the translator keeps the stops a storage-buffer descriptor, and with "
     "round 22's piece 1 the road decides it kept and reads it through its descriptor (no SPIR-V made: "
     "PLUGIN_RUN_NO_SPIRV=1)", .road = true },
   { "r_k23a", "r_k23a", "rk23a_vs", "rk23a_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL,
     rk23a_setup, rk23a_check, "1e-6 (halves); RenderBox's Gradient::color_out shape: a structure of two fixed arrays "
     "of halves (its Tables) passed to a helper that picks one by a run-time mode (a select of two pointers) and reads "
     "it at an index from data; the translator types the block as the structure itself (no runtime array), so it never "
     "keeps it, and with round 23's piece 1 the road types it the same way and decides it (no SPIR-V made: "
     "PLUGIN_RUN_NO_SPIRV=1)", .road = true },
   { "r_k24a", "r_k24", "rk24_vs", "rk24a_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL,
     rk23a_setup, rk24_check, "1e-6 (halves); round 24, kept buffers by the frontend's own analysis: a [[front_facing]] "
     "fragment (an argument kind the ported kept rules do not cover) reading a structure of two fixed arrays at an index "
     "from data; the translator never keeps such a block, the frontend keeps it (debt: a bounds-checked descriptor) and "
     "the bytes are the same on both roads; an NVK before round 24 asks the translator's module (PLUGIN_RUN_NO_SPIRV=1 "
     "fails there)", .road = true },
   { "r_k24b", "r_k24", "rk24_vs", "rk24b_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL,
     rk23a_setup, rk24_check, "1e-6 (halves); round 24: the same with a plain half pointer (a runtime array) indexed from "
     "data, which both the translator and the frontend keep; an NVK before round 24 asks the translator's module "
     "(PLUGIN_RUN_NO_SPIRV=1 fails there)", .road = true },
   { "r_k29_null", "r_k29", "rk29_vs", "rk29_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL,
     rk29_setup, rk29_check, "1e-6 (exact products); round 29, custom_mesh_vert's shape: a vertex function made without "
     "constants testing a pointer into a buffer it reads through a storage-buffer descriptor against null, with a "
     "constant buffer gated by whether a function constant is defined; on the road, no SPIR-V made (an NVK before round "
     "29 asks the translator's module and refuses it: PLUGIN_RUN_NO_SPIRV=1 fails there)", .road = true },
   { "r_k29_null_ab", "r_k29", "rk29ab_vs", "rk29_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL,
     rk29ab_setup, rk29ab_check, "1e-6 (exact products); round 29: the null test beside an argument buffer (an argument "
     "kind the kept-buffer port does not cover: its buffers decided by the frontend's own analysis); on the road, no "
     "SPIR-V made (an NVK before round 29 asks the translator's module and refuses it)", .road = true },
   { "r_k26", "r_k26", "rk26_vs", "rk26_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk26_setup,
     rk26_check, "1e-6 (exact sums and products); round 26, a function without an oracle: a pointer into a device grid that "
     "is null outside it (a phi with null, tested in the entry and in a helper), the lists it names read through it and the "
     "segments they index; the translator's lowered module is not made (a logical pointer has no null), and a development "
     "plugin with NVMTL_AIR_NIR_NO_ORACLE=1 makes it on the road, every buffer at its address, validated without an oracle",
     .road = true, .needs_env = "NVMTL_AIR_NIR_NO_ORACLE", .variant_log = "made WITHOUT AN ORACLE" },
   { "r_k26_release", "r_k26", "rk26_vs", "rk26_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk26_setup,
     rk26_check, "1e-6; round 26: r_k26 as a release plugin (or a development one without the switch) makes it; until round 28 "
     "the road refused it (the descriptor retry finds no lowered module of the translator's: no oracle) and the SPIR-V road "
     "ran the translator's module as it was; since round 29 production makes it on the road without an oracle, every buffer "
     "at its address, with the run-time checks (the access checker and the bindings held to the ABI)",
     .road = true, .unless_env = "NVMTL_AIR_NIR_NO_ORACLE", .variant_log = "without an oracle" },
   { "r_k29_noracle", "r_k26", "rk26_vs", "rk26_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk26_setup,
     rk26_check, "1e-6; round 29: a function without an oracle made by production (no switch): on the road, every buffer at "
     "its address by Metal's contract, the access checker and the bindings check at run time, no nir_validate (before "
     "round 29 it took the SPIR-V road)", .road = true, .unless_env = "NVMTL_AIR_NIR_NO_ORACLE", .variant_log = "without an oracle" },
   { "r_k26_text", "sa_text", "rk26_textvs", "textFragment_watchPreview", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0,
     NULL, NULL, rk26t_setup, rk26t_check, "exact (0); round 26: the system's text fragment (PLUGIN_RUN_EXTRA_AIR sa_text.metallib) "
     "in the experimental mode (NVMTL_AIR_NIR_NO_ORACLE=1), on the road, with a grid whose one cell's list is empty, then "
     "(PLUGIN_RUN_TIMES=2) with no cell, so the pointer is null: it returns 0 either way", .road = true,
     .needs_env = "NVMTL_AIR_NIR_NO_ORACLE", .variant_log = "made WITHOUT AN ORACLE", .vair = "r_k26" },
   { "r_k26_text_release", "sa_text", "rk26_textvs", "textFragment_watchPreview", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6,
     1, 0, NULL, NULL, rk26t_setup, rk26t_check, "exact (0); round 26: the system's text fragment as a release plugin makes it "
     "(without the switch); until round 28 refused by the road and made by the SPIR-V road (the translator's module as the "
     "plugin keeps it when its address lowering refuses); since round 29 on the road without an oracle, with the run-time checks",
     .road = true, .unless_env = "NVMTL_AIR_NIR_NO_ORACLE", .vair = "r_k26", .variant_log = "without an oracle" },
   { "r_k30_wide", "r_k30", "rk30_vs", "rk30w_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk30w_setup,
     rk30w_check, "exact; round 30: a ulong table kept by the frontend's own analysis read as 64-bit values (in range and "
     "wholly past its end: 0), its element form the frontend's (each access as itself, by Metal's buffer contract); until "
     "round 29 the translator's module was asked", .road = true },
   { "r_k30_store", "r_k30", "rk30_vs", "rk30s_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk30s_setup,
     rk30s_check, "exact; round 30: a float and a ulong buffer kept by the frontend's own analysis stored to (past their "
     "ends: dropped), the frontend's own element form; until round 29 the translator's module was asked", .road = true },
   { "r_k30_choice", "r_k30", "rk30_vs", "rk30a_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk30a_setup,
     rk30a_check, "1e-6; round 30: a pointer into one of two buffers indexed with data, chosen by an if and an else (a phi of "
     "two buffers' pointers): both kept, the descriptor chosen with the offset, as the translator's module joins its two "
     "storage buffers; until round 29 a pointer used as a value, and the translator's module was asked", .road = true },
   { "r_k30_argbuf", "r_k30", "rk30_vs", "rk30b_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk30b_setup,
     rk30b_check, "1e-6; round 30: an array of argument buffers indexed with data (a pointer and a scale each), kept by the "
     "frontend's own analysis, its pointer read in the frontend's own element form; until round 29 the translator's module "
     "was asked", .road = true },
   { "r_k29_text", "sa_text", "rk26_textvs", "textFragment_watchPreview", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6,
     1, 0, NULL, NULL, rk26t_setup, rk26t_check, "exact (0); round 29: textFragment_watchPreview in production (Isaac's choice "
     "of 2026-12-02): on the road without an oracle, the access checker and the bindings check at run time (before round 29 "
     "the SPIR-V road made it)", .road = true, .unless_env = "NVMTL_AIR_NIR_NO_ORACLE", .vair = "r_k26",
     .variant_log = "without an oracle" },
   { "r_k23b", "r_k23b", "rk23b_vs", "rk23b_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL,
     rk23b_setup, rk23b_check, "2e-3 (a half product); RenderBox's alpha_effect shape: a texture and a sampler the "
     "fragment passes to a helper Apple's compiler does not inline, which samples it, beside piece 1's Tables; the "
     "emitter passes the handles and inlines the helper, so its sample is the entry's own, and with round 23's piece 2 "
     "the road reads the helper's parameters as the entry's texture and sampler and decides the buffer (no SPIR-V "
     "made: PLUGIN_RUN_NO_SPIRV=1)", .road = true },
   { "r_k23c", "r_k23c", "rk23c_vs", "rk23c_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_k23c, NULL,
     rk23b_setup, rk23b_check, "2e-3 (a half product); RenderBox's primitive_image shape: a noise texture a function "
     "constant leaves out, passed with the image texture to a helper that samples it only under a bit of a state "
     "another constant gives, beside piece 1's Tables; the translator folds the disabled texture's sample to a null "
     "result (no data), and with round 23's piece 3 the road follows it into the helper and decides the buffer (no "
     "SPIR-V made: PLUGIN_RUN_NO_SPIRV=1)", .road = true },
   { "r_k23d", "r_k23d", "rk23d_vs", "rk23d_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_k23d, NULL,
     rk23d_setup, rk23d_check, "1e-5 (a product and a sum); RenderBox's path vertex stages, as a fragment: a buffer of "
     "segments a helper reads both as segments and as float2 pairs (raw), searched through a pointer phi and its "
     "select recurrence, the reading picked by a bit of a state a function constant gives; the search survives and its "
     "middle's offset is data, so the translator keeps the segments, and with round 23's piece 4 the road decides the "
     "same and reads them through their descriptor (no SPIR-V made: PLUGIN_RUN_NO_SPIRV=1)", .road = true },
   { "r_k23e", "r_k23e", "rk23e_vs", "rk23e_fs", { F32 }, NOC, MTLPrimitiveTypePoint, 0, 4, 1, 0, &fc_k23e, NULL,
     rk23e_setup, rk23e_check, "1e-6 (copies); CoreAnimation's fixed_frag_lpf_cpf arguments as a point draw: a "
     "[[point_coord]] under a function-constant gate the static initializer computes through a phi, which the "
     "translator keeps and so binds no point coordinate (an OpUndef, the gate true by the constants; z and w, which "
     "it reaches, not checked: compare the two roads' dumps), and two device "
     "buffers beside it, one indexed from a varying (not kept), one from the constant buffer (kept): with round 23's "
     "piece 5a the road reads an undef too and decides both buffers (no SPIR-V made: PLUGIN_RUN_NO_SPIRV=1)",
     .road = true },
   { "r_k18c", "r_k18c", "rk18c_vs", "rk18c_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk18c_setup,
     rk18c_check, "1e-6 (exact sums); a device buffer passed, as the entry's argument itself, to a helper with branches "
     "and a loop (not inlined by Apple's compiler) that reads it at the loop's counter and a constant: the emitter passes "
     "the descriptor's pointer (no byte cursor refused, no call spliced), the translator keeps no descriptor, and with "
     "round 18's part 2 the road says so itself (no SPIR-V made: PLUGIN_RUN_NO_SPIRV=1)", false, false, NULL, NULL,
     .road = true },
   { "r_k18d", "r_k18d", "rk18d_vs", "rk18d_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk18d_setup,
     rk18d_check, "1e-6 (exact sums); a device buffer and an index buffer passed, as the entry's arguments themselves, to "
     "a helper with branches (not inlined by Apple's compiler) that reads the first at indices it loads from the second: "
     "the translator keeps the first a descriptor and not the others, and with round 18's part 2 the road says so itself "
     "(no SPIR-V made: PLUGIN_RUN_NO_SPIRV=1)", false, false, NULL, NULL, .road = true },
   { "r_k18e", "r_k18e", "rk18e_vs", "rk18e_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_k18e, NULL,
     rk18e_setup, rk18e_check, "1e-6 (exact sums); a constant structure the static initializer fills from function "
     "constants, read through a select on another constant (CoreAnimation's FragmentShaderConfig): the translator "
     "folds the loads of its stored fields (fold_static_init_struct_fields), the index of w a literal and the branch on "
     "the mode one arm, and keeps no descriptor; with round 18 the road reads the module as so folded and says so itself "
     "(no SPIR-V made: PLUGIN_RUN_NO_SPIRV=1)", false, false, NULL, NULL, .road = true },
   { "r_k18f", "r_k18f", "rk18f_vs", "rk18f_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_k18f, NULL,
     rk18f_setup, rk18f_check, "1e-6 (exact sums); air.is_function_constant_defined of a constant the request does not "
     "give (a call the translator's text keeps, a value its planner branches on) beside one it gives: the translator "
     "keeps no descriptor, and with round 18 the road reads each use as that text has it and says so itself (no SPIR-V "
     "made: PLUGIN_RUN_NO_SPIRV=1)", false, false, NULL, NULL, .road = true },
   { "r_texlocal", "r_texlocal", "rtl_vs", "rtl_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rtl_setup,
     rtl_check, "1e-6; a texture handle stored into a local structure (as RenderBox's RB::Layer) that nothing reads back, "
     "the texture sampled through its argument (round 15)", false, false, NULL, NULL, .road = true },
   { "r_argbuf", "r_argbuf", "rab_vs", "rab_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rab_setup, rab_check,
     "4e-5 (sums of nearest samples and buffer values); argument buffers in both stages: fields, arrays of textures and "
     "samplers indexed at run time, nested ones, arrays of them", false, false, NULL, NULL },
   { "r_argbuf_data", "r_argbuf_data", "rab_vs", "rab_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rab_setup,
     rab_check, "4e-5; r_argbuf indexed by values read from buffers: an argument buffer the translator keeps a descriptor (a "
     "word array: its pointers two words each), on both roads since round 10", false, false, NULL, NULL, NULL, true },
   { "r_argbuf_reuse", "r_argbuf", "rab_vs", "rab_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rsr_setup,
     rsr_check, "4e-5; r_argbuf after six samplers of other states held heap slots and were released: no slot changes its "
     "sampler state", false, false, NULL, NULL },
   { "r_spos", "r_spos", "rsp_vs", "rsp_fs", { F32, F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rsp_setup, rsp_check,
     "exact; get_sample_position of the pass's 4 programmable positions (setSamplePositions:count:), by a literal and by "
     "a buffer's index, and past the eight-position payload (0), on the road since round 19", .road = true, .samples = 4,
     .spos = rsp_pos },
   { "r_rog", "r_rog", "rrog_vs", "rrog_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 2, 0, NULL, NULL, rrog_setup, rrog_check,
     "1e-6; raster order groups on [[color(0)]], a written texture and a device buffer (WindowServer's inplace_copy): "
     "bound as without them, no interlock, on both roads", false, false, NULL, NULL, NULL, true, NULL },
   { "r_fckept_a", "r_fckept", "fck_vs", "fck_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_fckept_a,
     NULL, rfck_setup, rfck_check_a, "exact; a kept buffer of a function made with constants, read past its end (round 14)",
     false, false, NULL, NULL, NULL, true },
   { "r_fckept_b", "r_fckept", "fck_vs", "fck_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, &fc_fckept_b,
     NULL, rfck_setup, rfck_check_b, "exact; r_fckept_a with the other constant set (round 14)",
     false, false, NULL, NULL, NULL, true },
   { "r_kept", "r_kept", "rk_vs", "rk_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rk_setup, rk_check,
     "exact; buffers the translator keeps descriptors: a ulong palette past its end and straddling it (0), a float and a "
     "ulong buffer written, past their ends (dropped, the straddling ulong whole)", false, false, NULL, NULL, NULL, true },
   { "r_oob_misaligned", "r_dummy", "rd_vs", "rd_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, romis_setup,
     romis_check, "exact; r_oob's palette bound at offset 4, read there as Metal reads it (each component bounds-checked), after a "
     "kernel wrote through unbound bindings", false, false, NULL, NULL, NULL, true },
   { "r_kept_mixed", "r_kept2", "rk2_vs", "rkm_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rkm_setup,
     rkm_check, "exact; a kept array of structs of mixed scalar widths, typed member by member: its ulong read and written "
     "whole (0 and dropped when it straddles the end)", false, false, NULL, NULL, NULL, true },
   { "r_kept_guarded", "r_kept2", "rk2_vs", "rkg_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rkg_setup,
     rkg_check, "exact; a kept word array (the raw form) stored to as floats, uints and float2s: stores past 4 GiB dropped "
     "by its guard, past the end by the bounds check, a straddling float2 split", false, false, NULL, NULL, NULL, true },
   { "r_dummy_rw", "r_dummy", "rd_vs", "rdr_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rdrw_setup,
     rdrw_check, "exact; an unbound kept buffer and an unbound texture_buffer read 0 after a kernel wrote through unbound ones",
     false, false, NULL, NULL, NULL, true },
   { "r_tile", "r_tile", "rt_vs", "rt_fs", { F32, MTLPixelFormatR32Float, MTLPixelFormatBGRA8Unorm }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL,
     rtile_setup, rtile_check, "exact; a tile function over 16x16 tiles after the draw (red times setTileBytes' 2, the second "
     "attachment plus one, a BGRA8Unorm third's red inverted), its compute kernel on the road", false, false, NULL, NULL, NULL, true, NULL, NULL,
     "NVMTL_TILE_SHADING" },
   { "r_tile_ms_dispatch", "r_tile_ms", "rtm_vs", "rtm_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL,
     rtmd_setup, rtmd_check, "1e-3 (half samples, averaged by the resolve); the multisampled tile function dispatched over a "
     "4-sample pass, its kernel (read_write texture2d_ms attachments) on the road (round 13)", .needs_env = "NVMTL_TILE_SHADING",
     .samples = 4 },
   { "r_tile_ms", "r_tile_ms", "rtm_vs", "rtm_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL,
     rtms_setup, rtms_check, "1e-6; a multisampled tile function that loops over its samples: it and its 4-sample tile "
     "pipeline are made (round 12: newFunctionWithName failed on both roads), not dispatched; the quad drawn as r_tile's",
     false, false, NULL, NULL, NULL, false, NULL, NULL, "NVMTL_TILE_SHADING" },
   { "r_minlod", "r_minlod", "rml_vs", "rml_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, rml_setup,
     rml_check, "1e-6; min_lod_clamp with bias (constant and from a buffer), with gradients, and of 0, on a 7-level texture of one "
     "value per level", false, false, NULL, NULL, NULL, true, NULL },
   { "r_dual", "r_dual", "rdual_vs", "rdual_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 6, 1, 0, NULL, NULL, setup_quad,
     rdual_check, "1e-6; [[color(0), index(1)]] blends attachment 0 with Source1Color and Source1Alpha", false, false,
     NULL, NULL, NULL, true, NULL, rdual_pdesc },
   { "r_tess_quad", "r_tess", "tq_vs", "tq_fs", { F32, F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 0, 1, 0, NULL, tq_vdesc, tq_setup,
     tq_check, "2e-5; quad patches, integer spacing, factor 4: s^2, t^3 and (s-1/2)^2 piecewise linear at i/4, the tint per "
     "patch and the patch id flat", false, false, NULL, NULL, NULL, true, &tq_int },
   { "r_tess_pow2", "r_tess", "tq_vs", "tq_fs", { F32, F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 0, 1, 0, NULL, tq_vdesc, tq_setup,
     tq_check, "2e-5; r_tess_quad with pow2 spacing at factor 3: 4 segments", false, false, NULL, NULL, NULL, true, &tq_pow2 },
   { "r_tess_fodd", "r_tess", "tq_vs", "tq_fs", { F32, F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 0, 1, 0, NULL, tq_vdesc, tq_setup,
     tq_frac_check, "2e-5; fractional odd spacing at 2.5: symmetric segments, not 3 equal ones", false, false, NULL, NULL, NULL,
     true, &tq_fodd },
   { "r_tess_feven", "r_tess", "tq_vs", "tq_fs", { F32, F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 0, 1, 0, NULL, tq_vdesc, tq_setup,
     tq_frac_check, "2e-5; fractional even spacing at 3.5: symmetric segments, not 4 equal ones", false, false, NULL, NULL, NULL,
     true, &tq_feven },
   { "r_tess_ccw", "r_tess", "tq_vs", "tq_fs", { F32, F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 0, 1, 0, NULL, tq_vdesc, tq_setup,
     tq_check, "2e-5; r_tess_quad with counter-clockwise output: the other face", false, false, NULL, NULL, NULL, true, &tq_ccw },
   { "r_tess_tri", "r_tess", "tt_vs", "tt_fs", { F32 }, NOC, MTLPrimitiveTypeTriangle, 0, 0, 1, 0, NULL, tt_vdesc, tt_setup,
     tt_check, "1e-4; triangle patches, two instances (instance_id), factors from a kernel per patch (one 0: not drawn), the "
     "patch id, a buffer at the instance", false, false, NULL, NULL, NULL, true, &tt_kern },
};
#undef F32
#undef NOC
