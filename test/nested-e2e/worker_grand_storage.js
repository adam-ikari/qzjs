/* Nested storage e2e: grandchild worker. Uses localStorage through a two-level relay (owner = main RT). */
onmessage = function () {
  var r = [];
  r.push('g-get=' + localStorage.getItem('gk1'));   /* written earlier by the main RT owner */
  localStorage.setItem('gkey', 'gval');             /* grandchild write -> should be visible to the main RT */
  r.push('g-len=' + localStorage.length);
  postMessage(r.join('|'));
};
