/*
 * Farx - Bilingual method-name aliasing (German -> English canonical).
 *
 * Every builtin method of Array, String, Map and Range can be called
 * with an English or a German name. The German spelling is mapped to
 * the canonical English name here, in one place, so the type checker
 * (semantic.c) and the runtime dispatcher (natives.c) always agree.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#ifndef FARX_METHOD_ALIAS_H
#define FARX_METHOD_ALIAS_H

#include <string.h>

static inline const char *fx_canon_method(const char *n) {
    static const struct { const char *de, *en; } MAP[] = {
        /* shared */
        {"laenge", "len"}, {"l\303\244nge", "len"},
        {"ist_leer", "is_empty"}, {"leer", "is_empty"},
        {"enthaelt", "contains"}, {"enth\303\244lt", "contains"},
        {"hat", "contains"}, {"ist_in", "contains"},
        {"leeren", "clear"},
        /* array */
        {"dran", "push"}, {"anhaengen", "push"}, {"drauf", "push"},
        {"wegnehmen", "pop"}, {"weg", "pop"},
        {"einfuegen", "insert"}, {"fuege_ein", "insert"},
        {"entfernen_bei", "remove_at"}, {"loesche_bei", "remove_at"},
        {"index_von", "index_of"}, {"finde", "index_of"},
        {"verbinden", "join"}, {"verbinde", "join"},
        {"abschnitt", "slice"}, {"stueck", "slice"},
        {"umkehren", "reverse"}, {"rueckwaerts", "reverse"},
        {"sortieren", "sort"}, {"sortiere", "sort"},
        {"erste", "first"}, {"letzter", "last"}, {"letzte", "last"},
        {"kopie", "clone"},
        /* string */
        {"gross", "upper"}, {"klein", "lower"},
        {"abschneiden", "trim"}, {"schnitt", "trim"},
        {"teile", "split"},
        {"beginnt_mit", "starts_with"},
        {"endet_mit", "ends_with"},
        {"ersetze", "replace"},
        {"untertext", "substring"}, {"teil", "substring"},
        {"zeichen_bei", "char_at"},
        {"als_zahl", "to_int"}, {"als_kommazahl", "to_float"},
        {"wiederhol", "repeat"},
        {"zeichen", "chars"},
        /* map */
        {"schluessel", "keys"}, {"schl\303\274ssel", "keys"},
        {"werte", "values"},
        {"holen", "get"}, {"hole", "get"},
        {"holen_oder", "get_or"}, {"hole_oder", "get_or"},
        {"entfernen", "remove"}, {"loeschen", "remove"},
        {"zusammenfuehren", "merge"}, {"vereine", "merge"},
        /* range */
        {"als_array", "to_array"},
        {NULL, NULL}
    };
    for (int i = 0; MAP[i].de; i++)
        if (strcmp(n, MAP[i].de) == 0) return MAP[i].en;
    return n;
}

#endif
