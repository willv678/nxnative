// DM_CAMERA_BLOCK: what the host's hook (nvn_remix.inc nxr_cam_draw) and its tests share: the table that says where a game keeps its world-to-clip matrix, and the 160-byte
// block the host makes of it each frame for shaders edited outside the chain (fragment buffer NXR_BUF_CAMERA) and for its own half-size kernel. Plain C.
//
// A game has no shader that knows last frame's camera, and its post passes often have none at all (Fire Emblem: Three Houses' composite has no matrix). The host reads this
// frame's matrix from a uniform block the game binds anyway, at a draw of a vertex shader the table names, keeps last frame's, and multiplies out
// reproj = last frame's world-to-clip * inverse(this frame's), which takes this frame's ndc to last frame's clip space. That product is near the identity and survives as
// floats, but only when it is formed in double: the two matrices carry a translation of the order of the camera's distance from the world's origin, which cancels in it.
//
// Conventions, the game's own and unchanged here: the matrix is 64 bytes, a column-major float4x4, clip = M * float4(world, 1). The view rows and the eye are read off it
// on the assumption every perspective camera of this shape satisfies: its rows 0 and 1 are the view's x and y rows scaled, and its row 3 (clip w) is minus the view's z row.
#ifndef NVN_REMIX_CAM_H
#define NVN_REMIX_CAM_H
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NXR_BUF_CAMERA 26         // the fragment buffer slot of the block (27 is the grass block, 28 to 30 the host's own words)
typedef struct {
    float reproj[16];   //   0  this frame's ndc -> last frame's clip (column-major); the identity when it is not usable
    float wv[3][4];     //  64  this frame's world-to-view rows: view x right, y up, z towards the viewer
    float eye[4];       // 112  the camera's place in the world, w = 1
    float jitter[4];    // 128  sub-pixel offsets of this frame (xy) and the last (zw): 0, the host does not jitter
    float flags[4];     // 144  x: 1 the block holds this frame's camera (else every byte is 0); y: 1 reproj is usable; z: 1 the camera did not move (reproj is the identity itself); w: blocks made so far, modulo 2^24
} nxr_camera;
_Static_assert(sizeof(nxr_camera) == 160, "the camera block");

// The table: `<shader key> <vs|ps> <uniform block> <byte offset> <name>` a line, fields separated by tabs or blanks, `#` a comment. Names: mW2P (the world-to-clip matrix,
// which the block is made of), and two the host only checks itself against where a later shader has them: mP2W (its inverse) and vEye (the camera's place).
// For DM_SHELL_GRASS_CULL (nvn_remix_grass.h), of a vertex shader: mL2W (its local-to-world matrix, 48 bytes: three rows of a 3x4), and where its vertices' position is:
// aPos (in local space: the shader has an mL2W row) or aPosW (in world space already), whose third field is the vertex attribute's location and whose fourth is 0
enum { NXR_CAM_W2P, NXR_CAM_P2W, NXR_CAM_EYE, NXR_CAM_L2W, NXR_CAM_APOS, NXR_CAM_APOSW, NXR_CAM_KINDS };
typedef struct { char key[20]; uint8_t stage, block, kind; uint32_t off; } nxr_cam_row;   // stage: 0 vertex, 1 fragment
typedef struct { nxr_cam_row *row; int n; } nxr_cam_table;
// 0, or the number of lines that were not taken (the first one's number in *bad_line). Rows are added to t (realloc)
static inline int nxr_cam_table_parse(const char *text, nxr_cam_table *t, int *bad_line) {
    static const char *const names[NXR_CAM_KINDS] = {"mW2P", "mP2W", "vEye", "mL2W", "aPos", "aPosW"};
    int bad = 0, ln = 0; if (bad_line) *bad_line = 0;
    while (*text) {
        const char *end = strchr(text, '\n'); size_t n = end ? (size_t)(end - text) : strlen(text); char line[256]; ln++;
        if (n >= sizeof line) n = sizeof line - 1;
        memcpy(line, text, n); line[n] = 0; text = end ? end + 1 : text + strlen(text);
        char *c = strchr(line, '#'); if (c) *c = 0;
        char key[64] = "", st[16] = "", name[32] = ""; unsigned block = 0, off = 0; int k = sscanf(line, "%63s %15s %u %u %31s", key, st, &block, &off, name);
        if (k < 1) continue;
        int stage = !strcmp(st, "vs") ? 0 : !strcmp(st, "ps") ? 1 : -1, kind = -1;
        for (int i = 0; i < NXR_CAM_KINDS; i++) if (!strcmp(name, names[i])) kind = i;
        if (k != 5 || stage < 0 || kind < 0 || block > (kind >= NXR_CAM_APOS ? 31u : 15u) || (kind >= NXR_CAM_APOS && (stage != 0 || off != 0)) || off > (1u << 20) || strlen(key) != 16 || strspn(key, "0123456789abcdef") != 16) { if (!bad++ && bad_line) *bad_line = ln; continue; }
        nxr_cam_row *r = realloc(t->row, (size_t)(t->n + 1) * sizeof *r); if (!r) return bad + 1;
        t->row = r; r += t->n++; memset(r, 0, sizeof *r); memcpy(r->key, key, 17); r->stage = (uint8_t)stage; r->block = (uint8_t)block; r->kind = (uint8_t)kind; r->off = off;
    }
    return bad;
}
static inline const nxr_cam_row *nxr_cam_find(const nxr_cam_table *t, const char *key, int stage, int kind) {
    // a live shader's key is the table's 16 digits and the library's suffix (`_b`, `_bx`, `_bf`): match its beginning, as DM_HALF_RES_AO_FS does
    for (int i = 0; i < t->n; i++) if (t->row[i].stage == stage && t->row[i].kind == kind && !strncmp(t->row[i].key, key, 16) && (key[16] == 0 || key[16] == '_')) return &t->row[i];
    return NULL;
}

// 4x4 in double, column-major (m[4 * column + row]). 0, or -1 for a matrix with no inverse
static inline int nxr_cam_inverse(const double m[16], double out[16]) {
    double a[4][8];
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) { a[r][c] = m[4 * c + r]; a[r][4 + c] = r == c; }
    for (int i = 0; i < 4; i++) {
        int p = i; for (int r = i + 1; r < 4; r++) if (fabs(a[r][i]) > fabs(a[p][i])) p = r;
        if (!(fabs(a[p][i]) > 0)) return -1;
        if (p != i) for (int c = 0; c < 8; c++) { double x = a[i][c]; a[i][c] = a[p][c]; a[p][c] = x; }
        double d = 1.0 / a[i][i]; for (int c = 0; c < 8; c++) a[i][c] *= d;
        for (int r = 0; r < 4; r++) if (r != i) { double f = a[r][i]; if (f != 0) for (int c = 0; c < 8; c++) a[r][c] -= f * a[i][c]; }
    }
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) { out[4 * c + r] = a[r][4 + c]; if (!isfinite(out[4 * c + r])) return -1; }
    return 0;
}
static inline void nxr_cam_mul(const double a[16], const double b[16], double out[16]) {
    for (int c = 0; c < 4; c++) for (int r = 0; r < 4; r++) { double s = 0; for (int k = 0; k < 4; k++) s += a[4 * k + r] * b[4 * c + k]; out[4 * c + r] = s; }
}
// The view rows (3x4) and the eye of a world-to-clip matrix. 0, or -1 when it is not a camera's (a zero or non-finite row)
static inline int nxr_cam_view(const float w2p[16], double wv[3][4], double eye[3]) {
    double row[4][4]; for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) row[r][c] = (double)w2p[4 * c + r];
    double sx = sqrt(row[0][0] * row[0][0] + row[0][1] * row[0][1] + row[0][2] * row[0][2]), sy = sqrt(row[1][0] * row[1][0] + row[1][1] * row[1][1] + row[1][2] * row[1][2]);
    if (!(sx > 0) || !(sy > 0) || !isfinite(sx) || !isfinite(sy)) return -1;
    for (int c = 0; c < 4; c++) { wv[0][c] = row[0][c] / sx; wv[1][c] = row[1][c] / sy; wv[2][c] = -row[3][c]; if (!isfinite(wv[2][c])) return -1; }
    for (int c = 0; c < 3; c++) eye[c] = -(wv[0][c] * wv[0][3] + wv[1][c] * wv[1][3] + wv[2][c] * wv[2][3]);
    return 0;
}

// What the host keeps from one frame to the next, and the rule for a cut: history is not usable when the eye moved further than cut_eye (world units) or the view
// direction turned further than the angle whose cosine is cut_cos, in one frame
typedef struct { int have; uint64_t frame; float w2p[16]; double eye[3], fwd[3]; uint32_t made; } nxr_cam_state;
typedef struct { double cut_eye, cut_cos; } nxr_cam_rule;
static inline nxr_cam_rule nxr_cam_rule_default(void) { return (nxr_cam_rule){300.0, 0.90630778703665}; }   // 3 m of a world in centimetres, 25 degrees
// This frame's block from its matrix (64 bytes as the game holds them) and the state, which then holds this frame. frame: the presented frame's number: history is usable
// only from the frame right before. 0, or -1 with *out all zeros and the state emptied (not a camera's matrix)
static inline int nxr_cam_block(nxr_cam_state *st, const float cur[16], uint64_t frame, const nxr_cam_rule *rule, nxr_camera *out) {
    double wv[3][4], eye[3], fwd[3]; memset(out, 0, sizeof *out);
    for (int i = 0; i < 16; i++) if (!isfinite(cur[i])) { st->have = 0; return -1; }
    if (nxr_cam_view(cur, wv, eye)) { st->have = 0; return -1; }
    for (int c = 0; c < 3; c++) fwd[c] = -wv[2][c];
    int usable = st->have && frame == st->frame + 1, still = 0;
    if (usable) {
        double d2 = 0, dot = 0; for (int c = 0; c < 3; c++) { d2 += (eye[c] - st->eye[c]) * (eye[c] - st->eye[c]); dot += fwd[c] * st->fwd[c]; }
        if (sqrt(d2) > rule->cut_eye || dot < rule->cut_cos) usable = 0;
    }
    double r[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    if (usable && !memcmp(cur, st->w2p, 64)) still = 1;   // the identity itself, not a product that rounds near it
    else if (usable) {
        double c[16], p[16], ci[16]; for (int i = 0; i < 16; i++) { c[i] = (double)cur[i]; p[i] = (double)st->w2p[i]; }
        if (nxr_cam_inverse(c, ci)) usable = 0; else nxr_cam_mul(p, ci, r);
    }
    for (int i = 0; i < 16; i++) out->reproj[i] = (float)r[i];
    for (int k = 0; k < 3; k++) for (int c = 0; c < 4; c++) out->wv[k][c] = (float)wv[k][c];
    for (int c = 0; c < 3; c++) out->eye[c] = (float)eye[c];
    out->eye[3] = 1; out->flags[0] = 1; out->flags[1] = (float)usable; out->flags[2] = (float)still; out->flags[3] = (float)(st->made++ & 0xffffff);
    st->have = 1; st->frame = frame; memcpy(st->w2p, cur, 64); memcpy(st->eye, eye, sizeof eye); memcpy(st->fwd, fwd, sizeof fwd);
    return 0;
}
#endif
