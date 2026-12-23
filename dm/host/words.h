// Optional code and data words of a module, chosen at launch (<module>.words.tsv beside <module>.patched.bin; loader.c map_image). One packed app can then offer a remaster's choices, such as
// the picture's shape, without a rewritten and newly signed binary for each. Rows: when, offset, stock word, new word (hex), note. `when` is `-` (always) or NAME=value[,NAME=value...],
// all of which the environment must hold. Every row's stock word is checked, chosen or not, and one that differs leaves the image as it was: the table belongs to one build of the game.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline int words_when(char *when) {   // 1 = the row applies, 0 = not, -1 = malformed
    if (!strcmp(when, "-")) return 1;
    int all = 1; char *save = NULL;
    for (char *t = strtok_r(when, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
        char *eq = strchr(t, '='); if (!eq || eq == t) return -1;
        *eq = 0; const char *v = getenv(t);
        if (!v || strcmp(v, eq + 1)) all = 0;
    }
    return all;
}

// → the number of words written; -1 with the reason in err, and nothing written. `text` is changed (tokenised).
static inline int words_apply(uint8_t *img, size_t size, char *text, char *err, size_t errn) {
    typedef struct { uint32_t off, val; } word_t;
    word_t *w = NULL; int n = 0, cap = 0, line = 0; char *save = NULL;
    for (char *l = strtok_r(text, "\r\n", &save); l; l = strtok_r(NULL, "\r\n", &save)) {
        line++;
        if (*l == '#' || !strncmp(l, "when\t", 5)) continue;
        char when[256]; unsigned long long off; unsigned stock, val; uint32_t have;
        if (sscanf(l, "%255[^\t]\t%llx\t%x\t%x", when, &off, &stock, &val) != 4 || (off & 3)) { snprintf(err, errn, "row %d is not when, offset, stock, new", line); goto bad; }
        if (off + 4 > size) { snprintf(err, errn, "%#llx is past the end", off); goto bad; }
        memcpy(&have, img + off, 4);
        if (have != stock) { snprintf(err, errn, "%#llx holds %08x, not %08x: another build", off, have, stock); goto bad; }
        int on = words_when(when);
        if (on < 0) { snprintf(err, errn, "row %d: `when` is not - or NAME=value", line); goto bad; }
        if (!on) continue;
        for (int i = 0; i < n; i++) if (w[i].off == off) { snprintf(err, errn, "%#llx is chosen twice", off); goto bad; }
        if (n == cap) { cap = cap ? cap * 2 : 64; word_t *g = realloc(w, (size_t)cap * sizeof *w); if (!g) { snprintf(err, errn, "out of memory"); goto bad; } w = g; }
        w[n++] = (word_t){(uint32_t)off, val};
    }
    for (int i = 0; i < n; i++) memcpy(img + w[i].off, &w[i].val, 4);
    free(w); return n;
bad:
    free(w); return -1;
}
