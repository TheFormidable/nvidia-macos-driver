// NullMoth NVIDIA driver for macOS
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// rt_card.h (round 24): the card test of rt_test.m. The scene: structure A (one geometry, a quad of two triangles in
// z = 0), structure B (two geometries: one triangle, then two triangles of opposite windings), and an instance
// structure of three instances with user IDs: A scaled and moved back (mask 1, ID 100), B turned about y and moved
// (mask 2, ID 200), A turned about z, scaled down and moved (mask 4, ID 300, its front face counter-clockwise). A grid
// of 48 x 48 rays from z = -10 with a slanted direction that is not normalized. Each case's results are checked against
// the CPU's reference (Metal's intersector: the closest hit in [min, max] among instances whose mask meets the ray's,
// barycentrics with the hit = (1 - u - v) v0 + u v1 + v v2, front facing when the vertices are clockwise seen from the
// ray in the object's space, flipped by the instance's counter-clockwise option; culling by facing, by opacity and by
// geometry kind; forced opacity) and written to OUTDIR/<case>.bin for the two roads' comparison byte by byte. Round 27:
// the prim-* cases bind structure B itself (a primitive structure) to rt_prim, MetalAbyss's rayOracle shape; their
// reference is B under one identity instance (mask 0xFF, user ID 0), the plugin's one-instance top level over it.

#define RT_W 48
#define RT_H 48

struct rt_out_h {
   uint32_t type;
   float distance;
   uint32_t primitive_id, geometry_id, instance_id, user_instance_id;
   float bu, bv;
   uint32_t front;
   uint32_t pad[3];
};

struct rt_params_h {
   uint32_t width, height, mask, cull, opacity, any, ocull, gcull;
   float origin0[4], step[4], dir[4], range[4];
};

struct rt_tri { float v[3][3]; };
struct rt_geom { const struct rt_tri *tris; unsigned n; };
struct rt_inst { float m[4][3]; uint32_t mask, user, blas, ccw; };   /* m: four columns of three (Metal's packed 4x3) */

static const struct rt_tri rt_quad[2] = {
   { { { -1, -1, 0 }, { 1, -1, 0 }, { 1, 1, 0 } } },
   { { { -1, -1, 0 }, { 1, 1, 0 }, { -1, 1, 0 } } },
};
static const struct rt_tri rt_b0[1] = {
   { { { -1.5f, -1, 0.5f }, { 0, 1.5f, 0.2f }, { 1.5f, -1, 0 } } },
};
static const struct rt_tri rt_b1[2] = {
   { { { -2, -2, 1 }, { -0.5f, -2, 1 }, { -0.5f, -0.5f, 1.2f } } },
   { { { 0.5f, 0.5f, 1.4f }, { 2, 2, 1.4f }, { 2, 0.5f, 1.4f } } },
};

static void
rt_scene_instances(struct rt_inst *in)
{
   memset(in, 0, 3 * sizeof *in);
   /* 0: A scaled by 1.5, at z = 5 */
   in[0] = (struct rt_inst){ { { 1.5f, 0, 0 }, { 0, 1.5f, 0 }, { 0, 0, 1.5f }, { 0.25f, 0, 5 } }, 1, 100, 0, 0 };
   /* 1: B turned 30 degrees about y, at (1, 0.5, 8) */
   const float c = cosf((float)M_PI / 6), s = sinf((float)M_PI / 6);
   in[1] = (struct rt_inst){ { { c, 0, -s }, { 0, 1, 0 }, { s, 0, c }, { 1, 0.5f, 8 } }, 2, 200, 1, 0 };
   /* 2: A turned 45 degrees about z, scaled by 0.6, at (-1, -1, 3), front face counter-clockwise */
   const float c2 = cosf((float)M_PI / 4) * 0.6f, s2 = sinf((float)M_PI / 4) * 0.6f;
   in[2] = (struct rt_inst){ { { c2, s2, 0 }, { -s2, c2, 0 }, { 0, 0, 0.6f }, { -1, -1, 3 } }, 4, 300, 0, 1 };
}

static void
rt_sub(float *r, const float *a, const float *b) { for (int i = 0; i < 3; i++) r[i] = a[i] - b[i]; }
static void
rt_cross(float *r, const float *a, const float *b)
{
   r[0] = a[1] * b[2] - a[2] * b[1];
   r[1] = a[2] * b[0] - a[0] * b[2];
   r[2] = a[0] * b[1] - a[1] * b[0];
}
static double
rt_dot(const float *a, const float *b) { return (double)a[0] * b[0] + (double)a[1] * b[1] + (double)a[2] * b[2]; }

/* the inverse of an affine 4x3 (columns): object = R^-1 (world - T) */
static void
rt_invert(const struct rt_inst *in, double inv[3][3])
{
   const float (*m)[3] = in->m;   /* m[col][row] */
   double a[3][3];
   for (int r = 0; r < 3; r++)
      for (int col = 0; col < 3; col++)
         a[r][col] = m[col][r];
   const double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                      a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
   inv[0][0] = (a[1][1] * a[2][2] - a[1][2] * a[2][1]) / det;
   inv[0][1] = (a[0][2] * a[2][1] - a[0][1] * a[2][2]) / det;
   inv[0][2] = (a[0][1] * a[1][2] - a[0][2] * a[1][1]) / det;
   inv[1][0] = (a[1][2] * a[2][0] - a[1][0] * a[2][2]) / det;
   inv[1][1] = (a[0][0] * a[2][2] - a[0][2] * a[2][0]) / det;
   inv[1][2] = (a[0][2] * a[1][0] - a[0][0] * a[1][2]) / det;
   inv[2][0] = (a[1][0] * a[2][1] - a[1][1] * a[2][0]) / det;
   inv[2][1] = (a[0][1] * a[2][0] - a[0][0] * a[2][1]) / det;
   inv[2][2] = (a[0][0] * a[1][1] - a[0][1] * a[1][0]) / det;
}

struct rt_hit { double t, u, v; uint32_t inst, geom, prim, front; };

/* every hit of one ray that survives the case's culling, nearest first in *best; returns how many */
static unsigned
rt_cpu_hits(const struct rt_params_h *p, const float *o, const float *d, const struct rt_inst *in, unsigned ninst,
            const struct rt_geom (*geoms)[2], const unsigned *ngeoms, struct rt_hit *best, struct rt_hit *all, unsigned cap)
{
   unsigned n = 0;
   best->t = INFINITY;
   for (uint32_t i = 0; i < ninst; i++) {
      if (!(in[i].mask & p->mask & 0xff))
         continue;
      double inv[3][3];
      rt_invert(&in[i], inv);
      float oo[3], od[3], ot[3];
      for (int r = 0; r < 3; r++)
         ot[r] = o[r] - in[i].m[3][r];
      for (int r = 0; r < 3; r++) {
         oo[r] = (float)(inv[r][0] * ot[0] + inv[r][1] * ot[1] + inv[r][2] * ot[2]);
         od[r] = (float)(inv[r][0] * d[0] + inv[r][1] * d[1] + inv[r][2] * d[2]);
      }
      const uint32_t b = in[i].blas;
      for (uint32_t g = 0; g < ngeoms[b]; g++) {
         for (uint32_t k = 0; k < geoms[b][g].n; k++) {
            const struct rt_tri *tr = &geoms[b][g].tris[k];
            float e1[3], e2[3], pv[3], tv[3], qv[3], nrm[3];
            rt_sub(e1, tr->v[1], tr->v[0]);
            rt_sub(e2, tr->v[2], tr->v[0]);
            rt_cross(pv, od, e2);
            const double det = rt_dot(e1, pv);
            if (fabs(det) < 1e-12)
               continue;
            rt_sub(tv, oo, tr->v[0]);
            const double u = rt_dot(tv, pv) / det;
            rt_cross(qv, tv, e1);
            const double v = rt_dot(od, qv) / det;
            const double t = rt_dot(e2, qv) / det;
            if (u < 0 || v < 0 || u + v > 1 || t < p->range[0] || t > p->range[1])
               continue;
            rt_cross(nrm, e1, e2);
            uint32_t front = rt_dot(nrm, od) < 0;   /* clockwise seen from the ray (left-handed view) */
            if (in[i].ccw)
               front ^= 1;
            if ((p->cull == 1 && front) || (p->cull == 2 && !front))
               continue;
            const bool opaque = p->opacity == 2 ? false : true;   /* the geometries are opaque */
            if ((p->ocull == 1 && opaque) || (p->ocull == 2 && !opaque))
               continue;
            if (p->gcull & 1)
               continue;   /* triangles skipped */
            struct rt_hit h = { t, u, v, i, g, k, front };
            if (n < cap)
               all[n] = h;
            n++;
            if (t < best->t)
               *best = h;
         }
      }
   }
   return n;
}

static bool
rt_near(double a, double b, double tol)
{
   return fabs(a - b) <= tol * fmax(1.0, fabs(b));
}

static int
rt_check(const char *name, const struct rt_params_h *p, const struct rt_out_h *out, const struct rt_inst *in, unsigned ninst,
         const struct rt_geom (*geoms)[2], const unsigned *ngeoms, unsigned *hits, bool front_too)
{
   unsigned bad = 0;
   *hits = 0;
   for (uint32_t y = 0; y < p->height; y++)
      for (uint32_t x = 0; x < p->width; x++) {
         const float o[3] = { p->origin0[0] + p->step[0] * (x + 0.5f), p->origin0[1] + p->step[1] * (y + 0.5f), p->origin0[2] };
         struct rt_hit best, all[16];
         const unsigned n = rt_cpu_hits(p, o, p->dir, in, ninst, geoms, ngeoms, &best, all, 16);
         const struct rt_out_h *g = &out[y * p->width + x];
         const char *why = NULL;
         if (g->pad[0] != 0xa5a5a5a5u)
            why = "not written";
         else if (!n) {
            if (g->type != 0 || g->distance != 0 || g->primitive_id || g->geometry_id || g->instance_id ||
                g->user_instance_id || g->bu != 0 || g->bv != 0 || g->front)
               why = "a hit where the reference misses (or a miss not all zero)";
         } else {
            (*hits)++;
            const struct rt_hit *h = &best;
            if (p->any) {   /* any hit the reference has */
               h = NULL;
               for (unsigned k = 0; k < n && k < 16; k++)
                  if (all[k].inst == g->instance_id && all[k].geom == g->geometry_id && all[k].prim == g->primitive_id)
                     h = &all[k];
            }
            if (g->type != 1)
               why = "a miss where the reference hits";
            else if (!h)
               why = "a hit the reference does not have";
            else if (g->instance_id != h->inst || g->geometry_id != h->geom || g->primitive_id != h->prim)
               why = "another primitive";
            else if (g->user_instance_id != in[h->inst].user)
               why = "user instance ID";
            else if (!rt_near(g->distance, h->t, 1e-4) || !rt_near(g->bu, h->u, 2e-4) || !rt_near(g->bv, h->v, 2e-4))
               why = "distance or barycentrics";
            else if (front_too && g->front != h->front)
               why = "front facing";
         }
         if (why && bad++ < 4)
            printf("  %s: ray (%u,%u): %s: got type %u t %.6f prim %u geom %u inst %u user %u bary (%.5f, %.5f) front %u; "
                   "reference %u hits, nearest t %.6f inst %u geom %u prim %u bary (%.5f, %.5f) front %u\n",
                   name, x, y, why, g->type, g->distance, g->primitive_id, g->geometry_id, g->instance_id, g->user_instance_id,
                   g->bu, g->bv, g->front, n, n ? best.t : 0.0, best.inst, best.geom, best.prim, best.u, best.v, best.front);
      }
   return (int)bad;
}

static id<MTLBuffer>
rt_buf(const void *data, size_t len)
{
   id<MTLBuffer> b = [dev newBufferWithLength:len ? len : 16 options:MTLResourceStorageModeShared];
   if (b && data)
      memcpy(b.contents, data, len);
   return b;
}

static id<MTLAccelerationStructure>
rt_build(MTLAccelerationStructureDescriptor *d)
{
   MTLAccelerationStructureSizes sz = [dev accelerationStructureSizesWithDescriptor:d];
   if (!sz.accelerationStructureSize) {
      printf("card: the plugin gives no size for a structure\n");
      return nil;
   }
   id<MTLAccelerationStructure> as = [dev newAccelerationStructureWithSize:sz.accelerationStructureSize];
   id<MTLBuffer> scratch = [dev newBufferWithLength:sz.buildScratchBufferSize ? sz.buildScratchBufferSize : 256 options:MTLResourceStorageModePrivate];
   if (!as || !scratch) {
      printf("card: a structure or its scratch was not made\n");
      return nil;
   }
   id<MTLCommandBuffer> cb = [queue commandBuffer];
   id<MTLAccelerationStructureCommandEncoder> e = [cb accelerationStructureCommandEncoder];
   if (!e) {
      printf("card: no acceleration-structure encoder\n");
      return nil;
   }
   [e buildAccelerationStructure:as descriptor:d scratchBuffer:scratch scratchBufferOffset:0];
   [e endEncoding];
   [cb commit];
   if (!wait_cb(cb)) {
      printf("card: a build did not complete in 2 s (status %ld)\n", (long)cb.status);
      return nil;
   }
   [scratch release];
   return as;
}

static MTLAccelerationStructureTriangleGeometryDescriptor *
rt_tri_geom(const struct rt_geom *g)
{
   float v[16 * 4];
   for (unsigned k = 0; k < g->n; k++)
      for (unsigned j = 0; j < 3; j++)
         for (unsigned c = 0; c < 3; c++)
            v[(k * 3 + j) * 4 + c] = g->tris[k].v[j][c];
   MTLAccelerationStructureTriangleGeometryDescriptor *gd = [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
   gd.vertexBuffer = rt_buf(v, g->n * 3 * 16);
   gd.vertexStride = 16;
   gd.vertexFormat = MTLAttributeFormatFloat3;
   gd.triangleCount = g->n;
   gd.opaque = YES;
   return gd;
}

struct rt_case {
   const char *name, *kernel;
   int use_table;           /* -1: no function constant */
   uint32_t mask, cull, opacity, any, ocull, gcull;
   int must_road;           /* round 29: with the road on, its pipeline must be the road's (not dispatched otherwise) */
};

static const struct rt_case rt_cases[] = {
   { "trace-all", "rt_trace", -1, 0xff, 0, 0, 0, 0, 0 },
   { "trace-mask5", "rt_trace", -1, 0x05, 0, 0, 0, 0, 0 },
   { "trace-mask2", "rt_trace", -1, 0x02, 0, 0, 0, 0, 0 },
   { "trace-cullback", "rt_trace", -1, 0xff, 2, 0, 0, 0, 0 },
   { "trace-cullfront", "rt_trace", -1, 0xff, 1, 0, 0, 0, 0 },
   { "trace-nonopaque", "rt_trace", -1, 0xff, 0, 2, 0, 0, 0 },
   { "trace-any", "rt_trace", -1, 0xff, 0, 0, 1, 0, 0 },
   { "trace-cullopaque", "rt_trace", -1, 0xff, 0, 0, 0, 1, 0 },
   { "trace-nonopaque-cullopaque", "rt_trace", -1, 0xff, 0, 2, 0, 1, 0 },
   { "trace-skiptri", "rt_trace", -1, 0xff, 0, 0, 0, 0, 1 },
   { "gated-null", "rt_gated", 0, 0xff, 0, 0, 0, 0, 0 },
   { "gated-table", "rt_gated", 1, 0xff, 0, 0, 0, 0, 0 },
   { "unused", "rt_unused", -1, 0x33, 0, 0, 0, 0, 0 },
   { "ptr3", "rt_ptr3", -1, 0, 0, 0, 0, 0, 0 },
   /* round 27: structure B bound itself, the intersector's defaults and accept-any */
   { "prim-all", "rt_prim", -1, 0xff, 0, 0, 0, 0, 0 },
   { "prim-any", "rt_prim", -1, 0xff, 0, 0, 1, 0, 0 },
   /* round 28: the cull modes and forced opacity of a family without instancing, at its own places (until round 27
    * both roads read them one argument early, single-level instancing's places: these fail there, except
    * prim-opaque, prim-nonopaque-cullopaque and prim-skiptri, which that reading happens to give right) */
   { "prim-cullback", "rt_prim", -1, 0xff, 2, 0, 0, 0, 0 },
   { "prim-cullfront", "rt_prim", -1, 0xff, 1, 0, 0, 0, 0 },
   { "prim-opaque", "rt_prim", -1, 0xff, 0, 1, 0, 0, 0 },
   { "prim-cullopaque", "rt_prim", -1, 0xff, 0, 0, 0, 1, 0 },
   { "prim-opaque-cullopaque", "rt_prim", -1, 0xff, 0, 1, 0, 1, 0 },
   { "prim-nonopaque-cullopaque", "rt_prim", -1, 0xff, 0, 2, 0, 1, 0 },
   { "prim-nonopaque-cullnonopaque", "rt_prim", -1, 0xff, 0, 2, 0, 2, 0 },
   { "prim-skiptri", "rt_prim", -1, 0xff, 0, 0, 0, 0, 1 },
   /* round 28: the instanced intersector's remaining forced-opacity cases */
   { "trace-opaque", "rt_trace", -1, 0xff, 0, 1, 0, 0, 0 },
   { "trace-opaque-cullopaque", "rt_trace", -1, 0xff, 0, 1, 0, 1, 0 },
   { "trace-nonopaque-cullnonopaque", "rt_trace", -1, 0xff, 0, 2, 0, 2, 0 },
   /* round 28: intersection queries (air.reset_intersection_query) over B itself and over the instances. Until round 27
    * the translator read a primitive query's mask from the i32 0 that follows the structure (no instance passed) and the
    * four parameters one argument late; the road refuses a query object (it takes the SPIR-V road) */
   { "qprim-all", "rq_prim", -1, 0xff, 0, 0, 0, 0, 0 },
   { "qprim-any", "rq_prim", -1, 0xff, 0, 0, 1, 0, 0 },
   { "qprim-cullback", "rq_prim", -1, 0xff, 2, 0, 0, 0, 0 },
   { "qprim-cullfront", "rq_prim", -1, 0xff, 1, 0, 0, 0, 0 },
   { "qprim-cullopaque", "rq_prim", -1, 0xff, 0, 0, 0, 1, 0 },
   { "qprim-opaque-cullopaque", "rq_prim", -1, 0xff, 0, 1, 0, 1, 0 },
   { "qprim-nonopaque-cullnonopaque", "rq_prim", -1, 0xff, 0, 2, 0, 2, 0 },
   { "qprim-skiptri", "rq_prim", -1, 0xff, 0, 0, 0, 0, 1 },
   { "qinst-all", "rq_inst", -1, 0xff, 0, 0, 0, 0, 0 },
   { "qinst-mask5", "rq_inst", -1, 0x05, 0, 0, 0, 0, 0 },
   { "qinst-cullback", "rq_inst", -1, 0xff, 2, 0, 0, 0, 0 },
   { "qinst-cullfront", "rq_inst", -1, 0xff, 1, 0, 0, 0, 0 },
   { "qinst-opaque-cullopaque", "rq_inst", -1, 0xff, 0, 1, 0, 1, 0 },
   { "qinst-nonopaque-cullnonopaque", "rq_inst", -1, 0xff, 0, 2, 0, 2, 0 },
   /* round 29: intersection queries on the road (air_rt_query): the two kernels above and rq_more (abort, the candidate's
    * distance, the world-space ray, the transforms and the object-space ray), which must take the road there; an NVK
    * before round 29 refuses a query object (the SPIR-V road: these fail with the road on) */
   { "r_k29-qprim-cullback", "rq_prim", -1, 0xff, 2, 0, 0, 0, 0, 1 },
   { "r_k29-qinst-mask5", "rq_inst", -1, 0x05, 0, 0, 0, 0, 0, 1 },
   { "r_k29-qmore-all", "rq_more", -1, 0xff, 0, 0, 0, 0, 0, 1 },
   { "r_k29-qmore-any", "rq_more", -1, 0xff, 0, 0, 1, 0, 0, 1 },
   { "r_k29-qmore-cullback-mask5", "rq_more", -1, 0x05, 2, 0, 0, 0, 0, 1 },
};

/* rt_ptr3's inputs: a float3 (16 bytes apart) and a half3 (8 bytes apart) per ray, behind two device pointers */
static float rt_p3(unsigned i, unsigned c) { return (float)(i % 97) * 0.25f + (float)c * 1.5f - 3.0f; }
static uint16_t rt_h3_bits(unsigned i, unsigned c)
{
   const float f = (float)((i * 7 + c * 3) % 41) * 0.125f - 2.0f;   /* exactly representable in half */
   union { float f; uint32_t u; } x = { f };
   const uint32_t sign = (x.u >> 16) & 0x8000, e = (x.u >> 23) & 0xff, m = x.u & 0x7fffff;
   if (!e)
      return (uint16_t)sign;
   return (uint16_t)(sign | ((e - 112) << 10) | (m >> 13));
}
static float rt_h3_value(unsigned i, unsigned c) { return (float)((i * 7 + c * 3) % 41) * 0.125f - 2.0f; }

static int
card(const char *path, const int64_t *c0)
{
   NSError *e = nil;
   id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@(path)] error:&e];
   if (!lib) {
      printf("card: library not made: %s\n", e.localizedDescription.UTF8String ?: "");
      return 1;
   }
   static const struct rt_geom geoms[2][2] = { { { rt_quad, 2 } }, { { rt_b0, 1 }, { rt_b1, 2 } } };
   static const unsigned ngeoms[2] = { 1, 2 };
   id<MTLAccelerationStructure> blas[2];
   for (int b = 0; b < 2; b++) {
      MTLPrimitiveAccelerationStructureDescriptor *d = [MTLPrimitiveAccelerationStructureDescriptor descriptor];
      NSMutableArray *gs = [NSMutableArray array];
      for (unsigned g = 0; g < ngeoms[b]; g++)
         [gs addObject:rt_tri_geom(&geoms[b][g])];
      d.geometryDescriptors = gs;
      blas[b] = rt_build(d);
      if (!blas[b] || counters_rose(c0))
         return 1;
   }
   struct rt_inst in[3];
   rt_scene_instances(in);
   MTLAccelerationStructureUserIDInstanceDescriptor id_desc[3];
   memset(id_desc, 0, sizeof id_desc);
   for (int i = 0; i < 3; i++) {
      for (int col = 0; col < 4; col++)
         for (int r = 0; r < 3; r++)
            id_desc[i].transformationMatrix.columns[col].elements[r] = in[i].m[col][r];
      id_desc[i].options = in[i].ccw ? MTLAccelerationStructureInstanceOptionTriangleFrontFacingWindingCounterClockwise : 0;
      id_desc[i].mask = in[i].mask;
      id_desc[i].intersectionFunctionTableOffset = 0;
      id_desc[i].accelerationStructureIndex = in[i].blas;
      id_desc[i].userID = in[i].user;
   }
   MTLInstanceAccelerationStructureDescriptor *td = [MTLInstanceAccelerationStructureDescriptor descriptor];
   td.instancedAccelerationStructures = @[ blas[0], blas[1] ];
   td.instanceCount = 3;
   td.instanceDescriptorBuffer = rt_buf(id_desc, sizeof id_desc);
   td.instanceDescriptorType = MTLAccelerationStructureInstanceDescriptorTypeUserID;
   td.instanceDescriptorStride = sizeof id_desc[0];
   id<MTLAccelerationStructure> tlas = rt_build(td);
   if (!tlas || counters_rose(c0))
      return 1;

   int failed = 0;
   for (unsigned c = 0; c < sizeof rt_cases / sizeof *rt_cases; c++) {
      const struct rt_case *k = &rt_cases[c];
      id<MTLFunction> fn;
      if (k->use_table >= 0) {
         MTLFunctionConstantValues *cv = [MTLFunctionConstantValues new];
         uint32_t v = (uint32_t)k->use_table;
         [cv setConstantValue:&v type:MTLDataTypeUInt atIndex:0];
         fn = [lib newFunctionWithName:@(k->kernel) constantValues:cv error:&e];
         [cv release];
      } else
         fn = [lib newFunctionWithName:@(k->kernel)];
      e = nil;
      id<MTLComputePipelineState> ps = fn ? [dev newComputePipelineStateWithFunction:fn error:&e] : nil;
      if (!ps) {
         printf("%-28s FAIL  pipeline not made: %s\n", k->name, e.localizedDescription.UTF8String ?: "(no function)");
         failed++;
         continue;   /* never dispatched with an object that was not made */
      }
      if (k->must_road && !(getenv("NVMTL_AIR_NIR") && !strcmp(getenv("NVMTL_AIR_NIR"), "0")) && strcmp(road_of(ps), "nir")) {
         printf("%-28s FAIL  took the %s road, which it must not with the road on (not dispatched)\n", k->name, road_of(ps));
         failed++;
         [ps release];
         [fn release];
         continue;
      }
      id<MTLIntersectionFunctionTable> ift = nil;
      if (k->use_table == 1) {
         MTLIntersectionFunctionTableDescriptor *id2 = [MTLIntersectionFunctionTableDescriptor intersectionFunctionTableDescriptor];
         id2.functionCount = 1;
         ift = [ps newIntersectionFunctionTableWithDescriptor:id2];
         if (!ift) {
            printf("%-28s FAIL  intersection function table not made\n", k->name);
            failed++;
            continue;
         }
         [ift setOpaqueTriangleIntersectionFunctionWithSignature:MTLIntersectionFunctionSignatureInstancing |
                                                                 MTLIntersectionFunctionSignatureTriangleData atIndex:0];
      }
      struct rt_params_h p = { RT_W, RT_H, k->mask, k->cull, k->opacity, k->any, k->ocull, k->gcull,
                               { -3.0f, -2.6f, -10.0f, 0 }, { 6.0f / RT_W, 5.6f / RT_H, 0, 0 }, { 0.07f, 0.03f, 1.3f, 0 },
                               { 0.5f, 1000.0f, 0, 0 } };
      const size_t out_len = (size_t)RT_W * RT_H * sizeof(struct rt_out_h);
      id<MTLBuffer> out = rt_buf(NULL, out_len);
      memset(out.contents, 0xcd, out_len);
      id<MTLCommandBuffer> cb = [queue commandBuffer];
      id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
      if (!ce) {
         printf("%-28s FAIL  no compute encoder\n", k->name);
         failed++;
         continue;
      }
      [ce setComputePipelineState:ps];
      const bool prim = !strcmp(k->kernel, "rt_prim") || !strcmp(k->kernel, "rq_prim");   /* round 27: structure B itself */
      const bool query = !strncmp(k->kernel, "rq_", 3);   /* round 28: a query's front facing is not read (0) */
      [ce setAccelerationStructure:prim ? blas[1] : tlas atBufferIndex:0];
      [ce setBuffer:out offset:0 atIndex:1];
      [ce setBytes:&p length:sizeof p atIndex:2];
      if (ift)
         [ce setIntersectionFunctionTable:ift atBufferIndex:3];
      id<MTLBuffer> p3 = nil, h3 = nil, src = nil;
      if (!strcmp(k->kernel, "rt_ptr3")) {
         p3 = rt_buf(NULL, RT_W * RT_H * 16);
         h3 = rt_buf(NULL, RT_W * RT_H * 8);
         for (unsigned i = 0; i < RT_W * RT_H; i++)
            for (unsigned c = 0; c < 4; c++) {
               ((float *)p3.contents)[i * 4 + c] = c < 3 ? rt_p3(i, c) : 1e30f;   /* the fourth word is padding */
               ((uint16_t *)h3.contents)[i * 4 + c] = c < 3 ? rt_h3_bits(i, c) : 0x7c00;
            }
         const uint64_t ptrs[2] = { p3.gpuAddress, h3.gpuAddress };
         src = rt_buf(ptrs, sizeof ptrs);
         [ce setBuffer:src offset:0 atIndex:4];
         [ce useResource:p3 usage:MTLResourceUsageRead];
         [ce useResource:h3 usage:MTLResourceUsageRead];
      }
      [ce useResource:blas[0] usage:MTLResourceUsageRead];
      [ce useResource:blas[1] usage:MTLResourceUsageRead];
      [ce dispatchThreads:MTLSizeMake(RT_W, RT_H, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
      [ce endEncoding];
      [cb commit];
      const bool done = wait_cb(cb);
      if (counters_rose(c0))
         return 1;
      if (!done) {
         printf("%-28s FAIL  the dispatch did not complete in 2 s (status %ld) - no more GPU work\n", k->name, (long)cb.status);
         return 1;
      }
      char bin[1200];
      snprintf(bin, sizeof bin, "%s/%s.bin", getenv("TMPDIR") ?: ".", k->name);
      FILE *f = fopen(bin, "wb");
      if (f) {
         fwrite(out.contents, 1, out_len, f);
         fclose(f);
      }
      unsigned hits = 0;
      int bad;
      if (!strcmp(k->kernel, "rt_ptr3")) {
         const float *w = out.contents;
         bad = 0;
         for (unsigned i = 0; i < RT_W * RT_H; i++)
            for (unsigned c = 0; c < 4; c++) {
               const float want = c < 3 ? rt_p3(i, c) + rt_h3_value(i, c) : (float)i;
               if (w[i * 4 + c] != want && bad++ < 4)
                  printf("  ptr3: element %u component %u: %g, the reference %g\n", i, c, w[i * 4 + c], want);
            }
      } else if (!strcmp(k->kernel, "rt_unused")) {
         const uint32_t *w = out.contents;
         bad = 0;
         for (uint32_t y = 0; y < RT_H; y++)
            for (uint32_t x = 0; x < RT_W; x++)
               bad += w[y * RT_W + x] != x * 3u + y * 1000u + k->mask;
      } else if (prim) {
         /* B under one identity instance: what the plugin's one-instance top level over B makes of it */
         const struct rt_inst ident = { { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, 0, 0 } }, 0xff, 0, 1, 0 };
         bad = rt_check(k->name, &p, out.contents, &ident, 1, geoms, ngeoms, &hits, !query);
      } else
         bad = rt_check(k->name, &p, out.contents, in, 3, geoms, ngeoms, &hits, !query);
      if (!strcmp(k->kernel, "rq_more")) {   /* round 29: the kernel's own checks of the world-space ray and the transforms */
         const struct rt_out_h *w = out.contents;
         for (unsigned i = 0; i < RT_W * RT_H; i++)
            if ((w[i].pad[1] != 0xa5a5a5a5u || w[i].pad[2] != 0xa5a5a5a5u) && bad++ < 4)
               printf("  %s: ray %u: %s\n", k->name, i, w[i].pad[1] != 0xa5a5a5a5u ? "the world-space ray's getters" :
                      "the committed instance's transforms or object-space ray");
      }
      printf("%-28s %s  road %s, %u of %u rays hit%s\n", k->name, bad ? "FAIL" : "PASS", road_of(ps), hits, RT_W * RT_H,
             bad ? "" : "");
      if (bad)
         printf("  %s: %d rays differ from the reference\n", k->name, bad);
      failed += bad != 0;
      [ift release];
      [p3 release];
      [h3 release];
      [src release];
      [out release];
      [ps release];
      [fn release];
   }
   printf("card: %d case(s) failed\n", failed);
   return failed ? 1 : 0;
}
