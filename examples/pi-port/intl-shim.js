/**
 * Minimal Intl for pi on qzjs: qzjs has no Intl at all, and pi only uses
 * Intl.Segmenter (pi-tui's string width). Grapheme segmentation here is an
 * approximation (marks, ZWJ sequences, emoji modifiers, regional-indicator
 * pairs, CRLF); the formatter shapes are just enough for libraries that
 * feature-detect them.
 */
(function () {
    if (typeof globalThis.Intl !== "undefined") return;
    function graphemes(str) {
        const cps = Array.from(str);
        const out = [];
        let i = 0;
        while (i < cps.length) {
            let seg = cps[i++];
            if (seg === "\r" && cps[i] === "\n") { seg += cps[i++]; out.push(seg); continue; }
            for (;;) {
                const cp = cps[i];
                if (cp === undefined) break;
                if (/[\p{Mark}\uFE0F\u20E3]/u.test(cp) || /\p{Emoji_Modifier}/u.test(cp)) { seg += cp; i++; continue; }
                if (cp === "\u200D" && cps[i + 1] !== undefined) { seg += cp + cps[i + 1]; i += 2; continue; }
                if (/^\p{Regional_Indicator}$/u.test(seg) && /^\p{Regional_Indicator}$/u.test(cp)) { seg += cp; i++; continue; }
                break;
            }
            out.push(seg);
        }
        return out;
    }
    globalThis.Intl = {
        Segmenter: function (locales, options) {
            const granularity = (options && options.granularity) || "grapheme";
            this.resolvedOptions = function () { return { locale: "en", granularity: granularity }; };
            this.segment = function (input) {
                const s = String(input);
                const segs = granularity === "grapheme" ? graphemes(s) : granularity === "word" ? s.split(/(\s+)/) : s.split("");
                let index = 0;
                const items = segs.map(function (segment) {
                    const item = { segment: segment, index: index, input: s };
                    index += segment.length;
                    return item;
                });
                items[Symbol.iterator] = Array.prototype[Symbol.iterator];
                return items;
            };
        },
        DateTimeFormat: function () {
            this.format = function (d) { return String(d === undefined ? new Date() : d); };
            this.resolvedOptions = function () { return { locale: "en-US" }; };
        },
        NumberFormat: function () {
            this.format = function (n) { return String(n); };
            this.resolvedOptions = function () { return { locale: "en-US" }; };
        },
        Collator: function () {
            this.compare = function (a, b) { a = String(a); b = String(b); return a < b ? -1 : a > b ? 1 : 0; };
            this.resolvedOptions = function () { return { locale: "en-US" }; };
        },
        getCanonicalLocales: function (l) { return l === undefined ? [] : Array.isArray(l) ? l.slice() : [String(l)]; },
    };
})();
