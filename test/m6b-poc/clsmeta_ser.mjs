// classMeta -> guest memory serialization (for C-side __set_clsmeta to read).
// Format documented in the qz_clsmeta comment in src/qzvm/guest_entry.c:
//   [count:i32][clsId0_itemOff:i32] x count  index table
//   item data packed back to back:
//     [clsId:i32][parent:i32(-1)][instSize:i32][ctorSlot:i32(-1)]
//     [nMethods:i32][nStatics:i32][nAccessors:i32][nStaticAccessors:i32][nStaticFields:i32]
//     [builtinParentStrId:i32(-1)]
//     methods          × nMethods        : [nameStrId:i32][slot:i32][n:i32][rest:i8][pad×3]
//     statics          × nStatics        : [nameStrId:i32][slot:i32][n:i32]
//     accessors        × nAccessors      : [nameStrId:i32][getSlot:i32][setSlot:i32]
//     staticAccessors  × nStaticAccessors: [nameStrId:i32][getSlot:i32][setSlot:i32]
//     staticFields     × nStaticFields   : [nameStrId:i32]   (declared names; values live in the statics table)
// nameStrId must align with the emitter's strings table (the emitter already assigns a strId per method name).
export function serializeClassMeta(L, mem, classMeta) {
  if (!classMeta || !classMeta.length) return 0;
  // first pass: compute bytes per item
  const items = classMeta.map(c => {
    const methods = Object.values(c.methods);
    const statics = Object.values(c.staticMethods);
    const accNames = [...new Set([...Object.keys(c.getters || {}), ...Object.keys(c.setters || {})])];
    const accessors = accNames.map(name => ({
      nameStrId: (c.getters[name] || c.setters[name]).nameStrId,
      getSlot: (c.getters[name] || {}).slot ?? -1,
      setSlot: (c.setters[name] || {}).slot ?? -1
    }));
    // Static accessors (static get/set) were not in the table before: `C.gs` on a class value
    // (factory class expression) could not be resolved on the in-module tier. Take the union of get/set
    // keys - an accessor with only a setter is equally valid.
    const saNames = [...new Set([...Object.keys(c.staticGetters || {}), ...Object.keys(c.staticSetters || {})])];
    const staticAccessors = saNames.map(name => ({
      nameStrId: (c.staticGetters[name] || c.staticSetters[name]).nameStrId,
      getSlot: (c.staticGetters[name] || {}).slot ?? -1,
      setSlot: (c.staticSetters[name] || {}).slot ?? -1
    }));
    const hdr = 52;
    const staticFields = (c.staticFieldOrder && c.staticFieldOrder.length
      ? c.staticFieldOrder.map(id => ({ nameStrId: id }))
      : Object.values(c.staticFields || {}).map(f => ({ nameStrId: f.nameStrId })));
    const staticOrder = (c.staticOrder || []).map(id => ({ nameStrId: id }));
    const methodsBytes = methods.length * 16;
    const staticsBytes = statics.length * 12;
    const accessorsBytes = accessors.length * 12;
    const staticAccessorsBytes = staticAccessors.length * 12;
    const staticFieldsBytes = staticFields.length * 4;
    const staticOrderBytes = staticOrder.length * 4;
    return { c, methods, statics, accessors, staticAccessors, staticFields, staticOrder,
             bytes: hdr + methodsBytes + staticsBytes + accessorsBytes + staticAccessorsBytes + staticFieldsBytes + staticOrderBytes };
  });
  const idxSize = 4 + items.length * 4;
  let total = idxSize + items.reduce((a, b) => a + b.bytes, 0);
  const base = L.alloc(total + 16);
  const v = new DataView(mem.buffer);
  v.setUint32(base, items.length, true);
  let cur = base + idxSize;
  items.forEach((it, i) => {
    v.setUint32(base + 4 + i * 4, cur, true);
    const c = it.c;
    v.setUint32(cur, c.id, true);
    v.setInt32(cur + 4, c.parent == null ? -1 : c.parent, true);
    // offset 8 = instance byte size (C-side new_dynamic allocates from it and writes the header in inline layout).
    // was a "class name strId" placeholder, never used - the C side does not need the class name (identity is located by clsId).
    v.setInt32(cur + 8, c.size || 0, true);
    v.setInt32(cur + 12, c.ctorSlot == null ? -1 : c.ctorSlot, true);
    v.setUint32(cur + 16, it.methods.length, true);
    v.setUint32(cur + 20, it.statics.length, true);
    v.setUint32(cur + 24, it.accessors.length, true);
    v.setUint32(cur + 28, it.staticAccessors.length, true);
    v.setUint32(cur + 32, it.staticFields.length, true);
    v.setInt32(cur + 36, c.builtinParentStrId ?? -1, true);
    v.setInt32(cur + 40, c.nameStrId ?? -1, true);
    v.setInt32(cur + 44, c.ctorLen ?? 0, true);
    v.setUint32(cur + 48, it.staticOrder.length, true);
    let q = cur + 52;
    for (const m of it.methods) {
      v.setUint32(q, m.nameStrId, true);
      v.setInt32(q + 4, m.slot, true);
      v.setInt32(q + 8, m.n, true);
      v.setInt8(q + 12, m.rest ? 1 : 0);
      q += 16;
    }
    for (const sm of it.statics) {
      v.setUint32(q, sm.nameStrId, true);
      v.setInt32(q + 4, sm.slot, true);
      v.setInt32(q + 8, sm.n, true);
      q += 12;
    }
    for (const ac of it.accessors) {
      v.setUint32(q, ac.nameStrId, true);
      v.setInt32(q + 4, ac.getSlot ?? -1, true);
      v.setInt32(q + 8, ac.setSlot ?? -1, true);
      q += 12;
    }
    for (const sac of it.staticAccessors) {
      v.setUint32(q, sac.nameStrId, true);
      v.setInt32(q + 4, sac.getSlot ?? -1, true);
      v.setInt32(q + 8, sac.setSlot ?? -1, true);
      q += 12;
    }
    for (const sf of it.staticFields) {
      v.setUint32(q, sf.nameStrId, true);
      q += 4;
    }
    for (const so of it.staticOrder) {
      v.setUint32(q, so.nameStrId, true);
      q += 4;
    }
    cur += it.bytes;
  });
  L.__set_clsmeta(base);
  return base;
}

// Global field table serialization: the emitter's fieldMap is global (offset is always (idx+1)*8),
// so injecting names in index order is enough for the C side to locate fields of any class instance.
// Layout: [count:i32][strOff:i32][len:i32] x count, with the string bodies right after.
export function serializeFields(L, mem, fields) {
  if (!fields || !fields.length) return 0;
  const blob = fields.map(n => Buffer.from(n, 'utf8'));
  const tbl = 4 + blob.length * 8;
  const total = tbl + blob.reduce((a, b) => a + b.length, 0);
  const base = L.alloc(total + 16);
  const v = new DataView(mem.buffer);
  v.setUint32(base, blob.length, true);
  let cur = base + tbl;
  blob.forEach((b, i) => {
    v.setUint32(base + 4 + i * 8, cur, true);
    v.setUint32(base + 8 + i * 8, b.length, true);
    new Uint8Array(mem.buffer, cur, b.length).set(b);
    cur += b.length;
  });
  L.__set_fields(base);
  return base;
}

// lambda synthThis table: trampoline slot metadata plus display name and source text for Function.prototype.toString.
// Layout: [slotBase:i32][count:i32] followed by count 36-byte rows:
// (slot, synth, n, rest, fnLen, nameOff, nameLen, srcOff, srcLen); name/src bytes follow rows.
export function serializeLamSynth(L, mem, lamMeta, trampSlots) {
  if (!lamMeta || !trampSlots) return 0;
  const byName = new Map(Object.values(lamMeta).filter(Boolean).map(m => [m.name, m]));
  const rows = [];
  for (const [fname, slot] of trampSlots) {
    const meta = byName.get(fname.replace(/\$t$/, ''));
    if (!meta) continue;
    const nameBuf = Buffer.from(meta.displayName || '', 'utf8');
    const srcBuf = Buffer.from(meta.src || '', 'utf8');
    const fnLen = meta.fnLen !== undefined ? meta.fnLen : Math.max(0, meta.n - (meta.synthThis ? 1 : 0) - (meta.rest ? 1 : 0));
    rows.push({ slot, meta, nameBuf, srcBuf, fnLen });
  }
  if (!rows.length) return 0;
  const nameBytes = rows.reduce((a, r) => a + r.nameBuf.length, 0);
  const srcBytes = rows.reduce((a, r) => a + r.srcBuf.length, 0);
  const rowBase = base => base + 8;
  const nameBase = base => rowBase(base) + rows.length * 36;
  const srcBase = base => nameBase(base) + nameBytes;
  const base = L.alloc(8 + rows.length * 36 + nameBytes + srcBytes + 8);
  const v = new DataView(mem.buffer);
  v.setInt32(base, 0, true);
  v.setInt32(base + 4, rows.length, true);
  let nameOff = 0, srcOff = 0;
  rows.forEach((r, i) => {
    const ro = rowBase(base) + i * 36;
    v.setInt32(ro, r.slot, true);
    v.setInt32(ro + 4, r.meta.synthThis ? 1 : 0, true);
    v.setInt32(ro + 8, r.meta.n, true);
    v.setInt32(ro + 12, r.meta.rest ? 1 : 0, true);
    v.setInt32(ro + 16, r.fnLen, true);
    v.setInt32(ro + 20, nameBase(base) + nameOff, true);
    v.setInt32(ro + 24, r.nameBuf.length, true);
    v.setInt32(ro + 28, srcBase(base) + srcOff, true);
    v.setInt32(ro + 32, r.srcBuf.length, true);
    if (r.nameBuf.length) new Uint8Array(mem.buffer, nameBase(base) + nameOff, r.nameBuf.length).set(r.nameBuf);
    if (r.srcBuf.length) new Uint8Array(mem.buffer, srcBase(base) + srcOff, r.srcBuf.length).set(r.srcBuf);
    nameOff += r.nameBuf.length;
    srcOff += r.srcBuf.length;
  });
  L.__set_lamsynth(base, rows.length);
  return base;
}
