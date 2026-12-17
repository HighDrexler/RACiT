/* Uses the existing present-interval rings; no sampling thread or file output.
 * Three graphs: FPS and frame time per frame (the last 128), then the average,
 * 1% low and 0.1% low FPS over the last 60 s (one point every 0.5 s, each over
 * the 10 s before it).
 *
 * The lines are drawn as geometry, not pixels: each segment is a quad with a
 * one-pixel edge on both sides whose alpha falls to 0, so the GPU's vertex
 * colour interpolation antialiases it, and the FPS and frame time graphs get
 * a fill under the line that fades out towards the bottom. Everything samples
 * the atlas' solid block, so no texture or shader changes. */

/* One triangle, per-vertex colour (the overlay interpolates it). */
static void pg_tri(ui_out* o, float x0, float y0, uint32_t c0, float x1, float y1, uint32_t c1,
                   float x2, float y2, uint32_t c2)
{
    if (o->n + 3 > o->cap) return;
    const float u = 2.0f / o->aw, v = 2.0f / o->ah;   /* inside the block */
    rsx_ui_vtx* p = o->v + o->n;
    p[0] = (rsx_ui_vtx){ x0, y0, u, v, c0 };
    p[1] = (rsx_ui_vtx){ x1, y1, u, v, c1 };
    p[2] = (rsx_ui_vtx){ x2, y2, u, v, c2 };
    o->n += 3;
}

static uint32_t pg_alpha(uint32_t c, unsigned a) { return (c & 0x00FFFFFFu) | ((uint32_t)a << 24); }

/* A segment `w` pixels wide plus a 1 px feather on each side. */
static void pg_seg(ui_out* o, float x0, float y0, float x1, float y1, float w, uint32_t c)
{
    float dx = x1 - x0, dy = y1 - y0;
    const float len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-4f) return;
    const float nx = -dy / len, ny = dx / len, h = w * .5f, f = h + 1.0f;
    const uint32_t z = pg_alpha(c, 0);
    /* core */
    pg_tri(o, x0 + nx * h, y0 + ny * h, c, x1 + nx * h, y1 + ny * h, c, x1 - nx * h, y1 - ny * h, c);
    pg_tri(o, x0 + nx * h, y0 + ny * h, c, x1 - nx * h, y1 - ny * h, c, x0 - nx * h, y0 - ny * h, c);
    /* feathers */
    pg_tri(o, x0 + nx * f, y0 + ny * f, z, x1 + nx * f, y1 + ny * f, z, x1 + nx * h, y1 + ny * h, c);
    pg_tri(o, x0 + nx * f, y0 + ny * f, z, x1 + nx * h, y1 + ny * h, c, x0 + nx * h, y0 + ny * h, c);
    pg_tri(o, x0 - nx * h, y0 - ny * h, c, x1 - nx * h, y1 - ny * h, c, x1 - nx * f, y1 - ny * f, z);
    pg_tri(o, x0 - nx * h, y0 - ny * h, c, x1 - nx * f, y1 - ny * f, z, x0 - nx * f, y0 - ny * f, z);
}

/* A polyline through n points, and (fill != 0) the area under it down to
 * `bottom`, `fill` alpha at the line fading to 0 at the bottom. */
static void pg_line(ui_out* o, const float* xs, const float* ys, unsigned n, float w, uint32_t c,
                    float bottom, unsigned fill)
{
    if (fill)
        for (unsigned i = 1; i < n; ++i) {
            const uint32_t a = pg_alpha(c, fill), z = pg_alpha(c, 0);
            pg_tri(o, xs[i - 1], ys[i - 1], a, xs[i], ys[i], a, xs[i], bottom, z);
            pg_tri(o, xs[i - 1], ys[i - 1], a, xs[i], bottom, z, xs[i - 1], bottom, z);
        }
    /* Joined, not segment by segment: separate quads leave a wedge-shaped gap
     * on the outside of every bend. Each point gets one offset along the
     * average of its two segments' normals (a miter, at most 2x long so a
     * spike doesn't shoot out), and neighbouring segments share it. */
    enum { PG_MAX = 256 };
    if (n < 2) return;
    if (n > PG_MAX) n = PG_MAX;
    float mx[PG_MAX], my[PG_MAX];
    for (unsigned i = 0; i < n; ++i) {
        float sx = 0, sy = 0;
        for (int s = 0; s < 2; ++s) {   /* the segments before and after point i */
            const unsigned a = s ? i : i - 1, b = s ? i + 1 : i;
            if ((s == 0 && i == 0) || (s == 1 && i + 1 >= n)) continue;
            const float dx = xs[b] - xs[a], dy = ys[b] - ys[a], len = sqrtf(dx * dx + dy * dy);
            if (len > 1e-4f) { sx += -dy / len; sy += dx / len; }
        }
        const float sl = sqrtf(sx * sx + sy * sy);
        if (sl < 1e-4f) { mx[i] = 0; my[i] = -1; continue; }
        float ux = sx / sl, uy = sy / sl, k = 1.0f;
        /* the miter's length: 1 / cos(half the bend), from either segment's normal */
        const unsigned a = i + 1 < n ? i : i - 1, b = a + 1;
        const float dx = xs[b] - xs[a], dy = ys[b] - ys[a], len = sqrtf(dx * dx + dy * dy);
        if (len > 1e-4f) { const float d = ux * (-dy / len) + uy * (dx / len); k = d > 0.5f ? 1.0f / d : 2.0f; }
        mx[i] = ux * k; my[i] = uy * k;
    }
    const float h = w * .5f, f = h + 1.0f;
    const uint32_t z = pg_alpha(c, 0);
    for (unsigned i = 1; i < n; ++i) {
        const unsigned p = i - 1;
        const float pax = xs[p] + mx[p] * h, pay = ys[p] + my[p] * h, pbx = xs[p] - mx[p] * h, pby = ys[p] - my[p] * h;
        const float qax = xs[i] + mx[i] * h, qay = ys[i] + my[i] * h, qbx = xs[i] - mx[i] * h, qby = ys[i] - my[i] * h;
        const float pfx = xs[p] + mx[p] * f, pfy = ys[p] + my[p] * f, pgx = xs[p] - mx[p] * f, pgy = ys[p] - my[p] * f;
        const float qfx = xs[i] + mx[i] * f, qfy = ys[i] + my[i] * f, qgx = xs[i] - mx[i] * f, qgy = ys[i] - my[i] * f;
        pg_tri(o, pax, pay, c, qax, qay, c, qbx, qby, c);   /* core */
        pg_tri(o, pax, pay, c, qbx, qby, c, pbx, pby, c);
        pg_tri(o, pfx, pfy, z, qfx, qfy, z, qax, qay, c);   /* feather, + side */
        pg_tri(o, pfx, pfy, z, qax, qay, c, pax, pay, c);
        pg_tri(o, pbx, pby, c, qbx, qby, c, qgx, qgy, z);   /* feather, - side */
        pg_tri(o, pbx, pby, c, qgx, qgy, z, pgx, pgy, z);
    }
}

static void racit_perf_overlay(ui_out* out, const rsx_ui_font* font)
{
    double frames[128]; unsigned count;
    float lows[N_OF(s_lows)][3]; unsigned nlows;
    char summary[64];
    LOCK();
    memcpy(summary, s_fps_text, sizeof summary);
    count = s_ft_n < N_OF(s_ft) ? s_ft_n : N_OF(s_ft);
    for (unsigned i = 0; i < count; ++i)
        frames[i] = s_ft[(s_ft_n - count + i) % N_OF(s_ft)];
    nlows = s_lows_n < N_OF(s_lows) ? s_lows_n : N_OF(s_lows);
    for (unsigned i = 0; i < nlows; ++i)
        memcpy(lows[i], s_lows[(s_lows_n - nlows + i) % N_OF(s_lows)], sizeof lows[i]);
    UNLOCK();
    if (!summary[0]) snprintf(summary, sizeof summary, "-- FPS / -- ms");
    const float px = (float)font->px, x = px * .6f, y = px * .5f;
    const float width = px * 27, height = px * 2.4f, line = (float)font->line_h;
    const float lw = px * .14f > 1.5f ? px * .14f : 1.5f;   /* line width */
    float xs[N_OF(s_lows) > 128 ? N_OF(s_lows) : 128], ys[N_OF(s_lows) > 128 ? N_OF(s_lows) : 128];
    rect(out, 0, 0, x + width + px, y + line * 4 + height * 3 + px,
         rgba(0, 0, 0, 180));
    text(out, x, y, summary, rgba(255, 230, 120, 255));
    for (int graph = 0; graph < 2; ++graph) {
        const float top = y + line * (graph ? 3 : 2) + height * graph;
        double maximum = graph ? 33.333 : 120.0;
        for (unsigned i = 0; i < count; ++i) {
            double value = graph ? frames[i] : frames[i] > 0 ? 1000.0 / frames[i] : 0;
            if (value > maximum) maximum = value;
        }
        char label[64];
        snprintf(label, sizeof label, graph ? "Frametime: 0 - %.1f ms" : "FPS: 0 - %.0f", maximum);
        text(out, x, top - line, label, rgba(210, 220, 235, 255));
        rect(out, x, top, x + width, top + height, rgba(35, 42, 52, 210));
        const float guide = top + height * (1.f - (float)((graph ? 16.666667 : 60.0) / maximum));
        pg_seg(out, x, guide, x + width, guide, 1.0f, rgba(125, 130, 140, 170));
        for (unsigned i = 0; i < count; ++i) {
            const double value = graph ? frames[i] : frames[i] > 0 ? 1000.0 / frames[i] : 0;
            xs[i] = x + width * ((float)(128 - count + i) + .5f) / 128.f;
            ys[i] = top + height * (1.f - (float)(value / maximum));
        }
        pg_line(out, xs, ys, count, lw, graph ? rgba(100, 190, 255, 255) : rgba(120, 230, 160, 255),
                top + height, 90);
    }
    /* The lows: one line each, average (green), 1% low (yellow), 0.1% low (red). */
    const uint32_t colour[3] = { rgba(120, 230, 160, 255), rgba(255, 210, 90, 255), rgba(255, 110, 100, 255) };
    const float top = y + line * 4 + height * 2;
    double maximum = 120.0;
    for (unsigned i = 0; i < nlows; ++i)
        for (int k = 0; k < 3; ++k) if (lows[i][k] > maximum) maximum = lows[i][k];
    char label[64];
    snprintf(label, sizeof label, "Avg / 1%% / 0.1%% low, 60 s: 0 - %.0f", maximum);
    text(out, x, top - line, label, rgba(210, 220, 235, 255));
    rect(out, x, top, x + width, top + height, rgba(35, 42, 52, 210));
    const float guide = top + height * (1.f - (float)(60.0 / maximum));
    pg_seg(out, x, guide, x + width, guide, 1.0f, rgba(125, 130, 140, 170));
    const float step = width / (float)N_OF(s_lows);
    for (int k = 2; k >= 0; --k) {
        for (unsigned i = 0; i < nlows; ++i) {
            xs[i] = x + step * ((float)(N_OF(s_lows) - nlows + i) + .5f);
            ys[i] = top + height * (1.f - (float)(lows[i][k] / maximum));
        }
        pg_line(out, xs, ys, nlows, lw, colour[k], top + height, 0);
    }
}
