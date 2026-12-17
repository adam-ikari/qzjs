/**
 * qzjs polyfill: URLPattern
 *
 * TC55/ECMA-429 requires URLPattern for URL matching.
 *
 * Delegates to urlpattern-polyfill (https://github.com/kenchris/urlpattern-polyfill,
 * MIT, zero dependencies), the official WHATWG URLPattern implementation.
 *
 * Entry is the subpath 'urlpattern-polyfill/urlpattern' (dist/urlpattern.js, pure
 * exports): the package root index.js assigns URLPattern directly onto
 * globalThis, which breaks qzjs's lazy semantics, so we avoid the root entry.
 *
 * At runtime it depends on global URL/URLSearchParams (canonicalizeHostname etc.
 * use `new URL('https://example.com')` as a base for parsing) -- in qzjs URL is a
 * lazy getter that loads on first access, so nothing extra is needed.
 *
 * Behavioral differences (in-house regex subset -> spec implementation):
 *   - The in-house implementation had incomplete ':name?'/'+'/'*' modifier
 *     support (e.g. empty-segment matching for optional segments); the official
 *     one has full modifier semantics, and all four gtest cases (:id, :x?, :x+,
 *     :x*) are compatible
 *   - Official parsing is stricter: invalid patterns throw TypeError (the
 *     in-house one silently tolerated some invalid strings)
 *   - exec() returns the same structure {input, groups, protocol...}, named
 *     groups match
 *
 * Size (minified): 3.1KB -> 21.2KB (+18.2KB).
 */
import { URLPattern } from 'urlpattern-polyfill/urlpattern';

function QZURLPattern(pattern, baseURL) {
  /* Relative string pattern (starting with '/') without a base: the official
   * implementation throws TypeError. The qzjs in-house semantics were that a
   * relative pattern matches any host -> convert to object form (missing
   * components = wildcard), same semantics. */
  if (typeof pattern === 'string' && baseURL === undefined &&
      pattern.length > 0 && pattern[0] === '/') {
    return new URLPattern({ pathname: pattern });
  }
  return new URLPattern(pattern, baseURL);
}

export function setupURLPattern() {
  globalThis.URLPattern = QZURLPattern;
}