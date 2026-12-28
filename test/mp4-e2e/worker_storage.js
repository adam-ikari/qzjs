/* M-P4 fixture: localStorage/sessionStorage proxy inside a PROCESS worker (section 10.2
 * single owner). All operations are synchronous APIs - they block round-trip to the main RT
 * owner via pal.storageSync; storageDomain distinguishes the routing target (localStorage /
 * sessionStorage are separate domains). */
onmessage = function () {
  var r = [];
  r.push('get=' + localStorage.getItem('k1'));        /* value written earlier by the main RT */
  localStorage.setItem('wkey', 'wval');                /* worker write -> should be visible to the main RT */
  r.push('len=' + localStorage.length);
  r.push('key0=' + localStorage.key(0));
  r.push('missing=' + localStorage.getItem('nope'));
  try {
    localStorage.setItem('big', 'x'.repeat(6 * 1024 * 1024));
    r.push('quota=no-throw');
  } catch (ex) { r.push('quota=' + ex.name); }
  localStorage.removeItem('k1');
  r.push('after-remove=' + localStorage.getItem('k1'));
  /* sessionStorage: separate-domain cross-process proxy - same key is isolated from localStorage */
  sessionStorage.setItem('skey', 'sval');
  r.push('ss-get=' + sessionStorage.getItem('skey'));
  r.push('ss-len=' + sessionStorage.length);
  r.push('ss-isolated=' + sessionStorage.getItem('wkey'));  /* localStorage key -> null */
  try {
    sessionStorage.setItem('big', 'x'.repeat(6 * 1024 * 1024));
    r.push('ss-quota=no-throw');
  } catch (ex) { r.push('ss-quota=' + ex.name); }
  postMessage(r.join('|'));
};
