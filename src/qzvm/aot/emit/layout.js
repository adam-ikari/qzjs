/* layout.js — heap/string/array layout constants and memory-helper emission
 * A piece split out of emitter.js; see the top comment of ../emitter.js for the module graph. */
"use strict";
const ts = require("typescript");

// ---------- main flow ----------
// ---------- strings (in-wasm representation, zero crossing) ----------
// handle = i64 high 16 bits 0x7FFA | low 32 bits = string struct offset (struct [len:i32][utf8 bytes]).
// Literals live in the data section (from STR_BASE); dynamic concatenation uses the bump heap (global0 starts at STR_BUMP).
// number->string uses a fixed scratch area (from SCRATCH).
const STR_TAG_HI = 0x7ffa;                       // string handle high-16-bits tag
const ARR_TAG_HI = 0x7ffb;                       // array handle high-16-bits tag (layout [len:i32][pad:i32][elem:i64 x N], elements from +8).
                                                 // 0x7FF8 is unusable: it is the canonical quiet NaN (host box(NaN) produces exactly that bit pattern),
                                                 // colliding with f64 arithmetic results -> any NaN would be misread as an array handle.
/* Reference-count block header (16 bytes prefixed to every bump allocation, before the data area):
 *   [hdr+0] = rc     : i32 reference count. 0 = free block, reusable by later allocations.
 *   [hdr+4] = size   : i32 total bytes covering "header + data" (reclamation advances by this to the next block).
 *   [hdr+8] = kind   : i32 block kind (K_* constants), decides how rc_dec walks child references.
 *   [hdr+12]= nslots : i32 number of handle-bearing slots in the data area (for uniform macrotask recursion).
 * Allocation still returns the data-area offset (hdr+16), so all existing field offsets [0]/[4]/[8]... keep their meaning. */
const RC_HDR = 16;
/* Block kinds: decide how rm/rc_dec interprets the data area during recursion. The host side interprets the same values (see qzvm.js). */
const K_PLAIN = 0;        // no child references (strings, num arrays, closure environments, etc.)
const K_POJO  = 1;        // object literal/instance: slots [4, size), one handle per 8 bytes
const K_ARR   = 2;        // array header: [0]=len [4]=cap [8]=dataOff; child references are one i64 each from dataOff
const SCRATCH = 16;                              // numstr temporary area (48 bytes: enough for 20 digits + sign + len)
const STR_BASE = 128;                            // standalone-tier literal section base (right after scratch, skipping [0,128))
const STR_BUMP = 128;                            // arena start when there are no literals (= STR_BASE; moved up when there are)
/* in-module merged-form layout (shares memory with libqzvm).
 * Rationale: the libqzvm wasi-libc heap grows up from __heap_base (~698KB), measured a heap top of
 * 7.19MiB after 50k objects; 12MiB is taken as the limit with headroom. The emitter arena sits entirely above it, and the literal section is raised another 8MiB. */
const INMOD_HOST_LIMIT = 12 << 20;               // libqzvm segment upper bound (12 MiB): emitter bump start
const INMOD_STR_BUMP   = INMOD_HOST_LIMIT;       // in-module bump heap start
const INMOD_TABLE_CAP = 514;      // fallback snapshot of libqzvm's exported table capacity; the real value depends on the link (addressed functions grow it), so callers that hold the host module must pass its actual table length as inModuleTableCap
const INMOD_TABLE_RESERVE = 4096; // slots available to the artifact's trampolines (closures + class methods)
const INMOD_STR_BASE   = 20 << 20;               // in-module literal section base (20 MiB: libqzvm segment 12MiB + arena 8MiB)
const INMOD_PAGES      = 1024;                   // 64 MiB (literal section [20MiB, 64MiB))

/* Standalone-tier memory layout (opts.memMiB = initial linear memory size in MiB, default 40, minimum 8).
 * in-module memory is imported from libqzvm, and its size is governed by --initial-memory in
 * src/qzvm/CMakeLists.txt, not here.
 *
 * Layout (key point: the arena must be at **high addresses** to grow on demand):
 *   scratch [16,64) / literal section [128, litEnd) / bump arena [arenaBase, ceil)
 * arenaBase = align8(litEnd) (literal-section usage is a compile-time constant known after the first emission pass);
 * the arena upper bound is not a compile-time constant but lives in a global; on overrun, memory.grow raises it
 * until memory reaches maxPages -- the arena is no longer a hard ceiling. */
function memLayout(opts) {
    const mib = (opts && opts.memMiB) || 40;
    if (!(mib >= 8)) throw new RangeError(`memMiB must be at least 8 (lower bound for the initial value), got ${mib}`);
    const pages = Math.ceil(mib * 16);
    // Upper bound = the maximum page count the 32-bit address space can express (65536 pages = 4 GiB).
    // No longer "initial x N" -- when arrays grow geometrically the old blocks are not reclaimed, so the peak is ~2x the final size,
    // and a fixed cap would kill at the peak; 4 GiB is the physical limit.
    const maxPages = 65536;
    return { pages, maxPages };
}

// String helper functions (one per module, called by emitter with call)

// Advance the bump heap: emitDelta pushes the delta (i32); the new value passes the qzs_ckmem guard (traps on overrun) and is written back to global0.
function emitBumpGrow(m, emitDelta) {
    m.globalGet(0); emitDelta(); m.i32Add(); m.call("qzs_ckmem"); m.globalSet(0);
}
/* Allocate emitTotal bytes: the bump grows past the guard and is then backed off, leaving "data-area offset" (i32) on the stack.
 * Each allocation is prefixed with an RC_HDR-byte block header: [rc][size][kind][nslots] (see K_* and the RC_HDR comment).
 * Returns the data-area offset (hdr+RC_HDR), so all existing field offsets [0]/[4]/[8]... keep their meaning.
 * hdr is recomputed as `bump - total` (emitTotal is a constant/localGet: no allocation, safe to re-evaluate),
 * so no temporary local or global scratch is needed.
 * kind/nslots are settled by the caller after this function returns (most blocks have no child references and default to 0). */
function emitBumpAlloc(m, emitTotal, fl) {
    fl = fl === undefined ? m.freeGlobals : fl;      // callers need not pass it repeatedly (m.freeGlobals is bound by emitAll)
    const total = () => { emitTotal(); m.i32Const(RC_HDR); m.i32Add(); };   // header + data
    const hdr = () => { m.globalGet(0); total(); m.i32Sub(); };             // block header offset
    /* Try the free chain first: blocks whose rc reached zero were hung there by qzs_rc_dec or the host GC sweep (chain nodes reuse the block header [hdr+0] to store next).
     * Only the **first block with enough size** is reused, without splitting the remainder -- splitting requires writing another block header,
     * and for the current load (same-size objects allocated repeatedly) the gain is zero.
     * All state lives in globals (freeCur/freeHit), because this function is called in the middle of arbitrary expression evaluation
     * and cannot safely add wasm locals. With fl=undefined (no free chain) it goes straight to bump. */
    if (fl !== undefined) {
        m.i32Const(0); m.globalSet(fl.hit);                        // clear the hit slot before each allocation
        m.globalGet(fl.list); m.globalSet(fl.cur);                 // cur = chain head
        m.block("void"); m.loop("void");
          m.globalGet(fl.cur); m.i32Eqz(); m.brIf(1);              // empty chain -> exit
          /* Order matters: push cur first, then i32Load (address=cur, giving the block's old size), and only then compute the requested size total.
           * Previously total() came before i32Load -> the load treated the **size** total as an address, reading memory[total+4],
           * compared that garbage with the requested size, matched the wrong node and wrote garbage into the header size
           * (measured after reuse: hdr=184 size=2147155968, breaking the block chain). */
          m.globalGet(fl.cur); m.i32Load(2, 4); total(); m.i32GeU();
          m.ifBlock("void");
            m.globalGet(fl.cur); m.i32Load(2, 0); m.globalSet(fl.list);   // chain head = cur.next
            m.globalGet(fl.cur); m.i32Const(1); m.i32Store(2, 0);         // rc = 1 (overwrites the chain next pointer)
            m.globalGet(fl.cur); total(); m.i32Store(2, 4);               // size = total
            /* kind/nslots **must be cleared**: a free-chain node's [hdr+8]/[hdr+12] still hold the previous occupant's values.
             * Not clearing leaves ghost references -- measured after reusing a {id,name,tags} block, the GC walked the already-overwritten data area using the old kind=K_ARR/nslots=2,
             * treated garbage pointers as roots -> a whole round with freed=0 (objects never reclaimed).
             * The caller then settles the real kind/nslots as needed. */
            m.globalGet(fl.cur); m.i32Const(0); m.i32Store(2, 8);
            m.globalGet(fl.cur); m.i32Const(0); m.i32Store(2, 12);
            m.globalGet(fl.cur); m.i32Const(RC_HDR); m.i32Add(); m.globalSet(fl.hit);  // data-area offset
            m.br(2);                                                      // break out of loop+block
          m.end();
          m.globalGet(fl.cur); m.i32Load(2, 0); m.globalSet(fl.cur);      // cur = cur.next
          m.br(0);
        m.end(); m.end();
    }
    if (fl === undefined) {                            // no free chain (no globals bound) -> pure bump path
      emitBumpGrow(m, total);
      hdr(); m.i32Const(1); m.i32Store(2, 0);
      hdr(); total(); m.i32Store(2, 4);
      hdr(); m.i32Const(0); m.i32Store(2, 8);
      hdr(); m.i32Const(0); m.i32Store(2, 12);
      hdr(); m.i32Const(RC_HDR); m.i32Add();           // -> data-area offset
      return;
    }
    m.globalGet(fl.hit); m.i32Eqz();
    m.ifBlock("void");
      emitBumpGrow(m, total);
      hdr(); m.i32Const(1); m.i32Store(2, 0);          // [hdr+0]  = rc = 1 (a fresh block is owned by the caller)
      hdr(); total(); m.i32Store(2, 4);                // [hdr+4]  = size
      hdr(); m.i32Const(0); m.i32Store(2, 8);          // [hdr+8]  = kind (no child references by default)
      hdr(); m.i32Const(0); m.i32Store(2, 12);         // [hdr+12] = nslots
      hdr(); m.i32Const(RC_HDR); m.i32Add(); m.globalSet(fl.hit);   // new block data-area offset
    m.end();
    m.globalGet(fl.hit);                               // -> data-area offset (i32)
}
// Settle a new bump value directly: emitNewVal pushes newBump (i32), which passes the qzs_ckmem guard and is written back to global0.
function emitBumpSet(m, emitNewVal) {
    emitNewVal(); m.call("qzs_ckmem"); m.globalSet(0);
}
// Basic memory helpers (qzs_ckmem / qzs_memcpy): shared by num-array growth and the string path,
// so they are emitted unconditionally (with --interp fully falling back there are no string helpers, but num arrays still need these two).
function emitMemHelpers(m, strBase, arenaCeilGlobal, maxPages, freeListGlobal) {
    // qzs_ckmem(newBump:i32) -> i32: bump overrun guard + automatic growth.
    // Layout: the literal section is fixed at low addresses [.., strBase), the arena grows up in [strBase, ceil).
    // The arena upper bound lives in a global (arenaCeilGlobal); on overrun memory.grow raises it,
    // until memory reaches maxPages; only then qz.oom (the host throws RangeError, catchable).
    // Thus the arena is no longer a compile-time hard cap but grows on demand up to the wasm memory limit.
    m.declareFunc("qzs_ckmem", ["i32"], ["i32"]);
    m.startBody("qzs_ckmem", ["i32"], []);
    if (arenaCeilGlobal === undefined) {          // fallback: no growth (in-module tier, memory managed by the C side)
        m.localGet(0); m.i32Const(strBase); m.i32GtU();
        m.ifBlock("void"); m.call("qz.oom"); m.unreachable(); m.end();
    } else {
        m.localGet(0); m.globalGet(arenaCeilGlobal); m.i32GtU();
        m.ifBlock("void");
        // grow 32 pages (2 MiB) at a time until enough or the cap
        m.block("void"); m.loop("void");
        m.i32Const(maxPages); m.memorySize(); m.i32GtU();   // room left to grow?
        m.i32Eqz(); m.brIf(1);                              // at the cap -> exit the loop
        m.i32Const(32); m.memoryGrow(); m.drop();            // grow 32 pages
        m.memorySize(); m.i32Const(16); m.i32Shl(); m.globalSet(arenaCeilGlobal);   // ceil = pages*64KiB
        m.globalGet(arenaCeilGlobal); m.localGet(0); m.i32GeU(); m.brIf(1);          // enough -> exit
        m.br(0);
        m.end(); m.end();
        m.localGet(0); m.globalGet(arenaCeilGlobal); m.i32GtU();
        m.ifBlock("void"); m.call("qz.oom"); m.unreachable(); m.end();
        m.end();
    }
    m.localGet(0);
    m.endBody();
    // qzs_memcpy(dest, src, n): 8-byte blocks first (i64.load/store, wasm allows unaligned), then the tail bytes.
    // A byte-by-byte version is too slow for the small n of each append (~178ns/byte in a real context).
    m.declareFunc("qzs_memcpy", ["i32", "i32", "i32"], []);
    m.startBody("qzs_memcpy", ["i32", "i32", "i32"]);
    m.localGet(0); m.localSet(5);                        // dest → 5
    m.localGet(1); m.localSet(4);                        // src → 4
    m.localGet(2); m.localSet(3);                        // n → 3
    // 8-byte blocks
    m.block("void"); m.loop("void");
    m.localGet(3); m.i32Const(8); m.i32LtU(); m.brIf(1);
    m.localGet(5); m.localGet(4); m.i64Load(0, 0); m.i64Store(0, 0);
    m.localGet(5); m.i32Const(8); m.i32Add(); m.localSet(5);
    m.localGet(4); m.i32Const(8); m.i32Add(); m.localSet(4);
    m.localGet(3); m.i32Const(8); m.i32Sub(); m.localSet(3);
    m.br(0); m.end(); m.end();
    // tail bytes
    m.block("void"); m.loop("void");
    m.localGet(3); m.i32Eqz(); m.brIf(1);
    m.localGet(5); m.localGet(4); m.i32Load8U(0, 0); m.i32Store8(0, 0);
    m.localGet(5); m.i32Const(1); m.i32Add(); m.localSet(5);
    m.localGet(4); m.i32Const(1); m.i32Add(); m.localSet(4);
    m.localGet(3); m.i32Const(1); m.i32Sub(); m.localSet(3);
    m.br(0); m.end(); m.end();
    m.endBody();
    // ── reference counting (deterministic reclamation) ──────────────────────
    // qzs_rc_inc(off:i32): data-area off -> block header = off-RC_HDR, rc+1.
    m.declareFunc("qzs_rc_inc", ["i32"], []);
    m.startBody("qzs_rc_inc", []);
    m.localGet(0); m.i32Const(RC_HDR); m.i32Sub();                   // hdr (write address)
    m.localGet(0); m.i32Const(RC_HDR); m.i32Sub(); m.i32Load(2, 0); m.i32Const(1); m.i32Add(); m.i32Store(2, 0);
    m.endBody();
    /* qzs_rc_dec(off:i32): rc-1; on zero, reclaim cascadingly and hang on the free chain.
     * Free chain: the block header [hdr+0] is reused as next (rc=0 is meaningless), chain head = freeList global.
     * locals: 1=hdr 2=size 3=kind 4=p 5=end 6=tmp 7=child(i64) */
    m.declareFunc("qzs_rc_dec", ["i32"], []);
    m.startBody("qzs_rc_dec", ["i32", "i32", "i32", "i32", "i32", "i32", "i64"]);
    m.localGet(0); m.i32Const(RC_HDR); m.i32Sub(); m.localSet(1);        // hdr
    m.localGet(1); m.localGet(1); m.i32Load(2, 0); m.i32Const(1); m.i32Sub(); m.i32Store(2, 0);
    m.localGet(1); m.i32Load(2, 0); m.i32Eqz(); m.ifBlock("void");
    m.localGet(1); m.i32Load(2, 8); m.localSet(3);                       // kind
    m.localGet(1); m.i32Load(2, 4); m.localSet(2);                       // size (including header)
    // Child-slot range: p..end. ARR -> [dataOff, dataOff+len*8); POJO -> [off+8, hdr+size); otherwise empty.
    m.localGet(3); m.i32Const(K_ARR); m.i32Eq(); m.ifBlock("void");
    m.localGet(0); m.i32Load(2, 8); m.localSet(4);                       // p = dataOff
    m.localGet(4); m.localGet(0); m.i32Load(2, 0); m.i32Const(8); m.i32Mul(); m.i32Add(); m.localSet(5);
    m.else_();
    m.localGet(3); m.i32Const(K_POJO); m.i32Eq(); m.ifBlock("void");
    m.localGet(0); m.i32Const(8); m.i32Add(); m.localSet(4);             // p = off + 8 (skip clsId/size)
    m.localGet(1); m.localGet(2); m.i32Add(); m.localSet(5);             // end = hdr + size
    m.else_();
    m.i32Const(0); m.localSet(4); m.localGet(4); m.localSet(5);          // empty range
    m.end(); m.end();
    m.block("void"); m.loop("void");
    m.localGet(4); m.localGet(5); m.i32GeU(); m.brIf(1);
    m.localGet(4); m.i64Load(3, 0); m.localSet(7);                       // child
    // Recurse only for heap handles (0x7FF9/0x7FFE/0x7FFA/0x7FFB) that fall inside the arena; f64 bit patterns and literals are skipped.
    m.localGet(7); m.i64Const(32n); m.i64ShrU(); m.i64Const(0x7ff9n); m.i64Eq();
    m.localGet(7); m.i64Const(32n); m.i64ShrU(); m.i64Const(0x7ffen); m.i64Eq(); m.i32Or();
    m.localGet(7); m.i64Const(32n); m.i64ShrU(); m.i64Const(0x7ffan); m.i64Eq(); m.i32Or();
    m.localGet(7); m.i64Const(32n); m.i64ShrU(); m.i64Const(0x7ffbn); m.i64Eq(); m.i32Or();
    m.ifBlock("void");
    m.localGet(7); m.i32WrapI64(); m.i32Const(strBase); m.i32GeU();
    m.ifBlock("void");
    m.localGet(7); m.i32WrapI64(); m.call("qzs_rc_dec");
    m.end(); m.end();
    m.localGet(4); m.i32Const(8); m.i32Add(); m.localSet(4);
    m.br(0);
    m.end(); m.end();
    m.localGet(1); m.globalGet(freeListGlobal); m.i32Store(2, 0);        // hdr[0] = chain head
    m.localGet(1); m.globalSet(freeListGlobal);                          // chain head = hdr
    m.end();
    m.endBody();
}
function emitStringHelpers(m) {
    // qzs_numstr(dest:i32, n:i64) -> i32 (writes [dest]=len:i32, digits@dest+4; returns dest)
    // locals: 2=pos(i32), 3=count(i32), 4=neg(i32), 5=mag32(i32), 6=nn64(i64)
    // Small values (<=0xFFFFFFFF) use i32 division (hardware); large values fall back to i64 (software libcall, slow).
    m.declareFunc("qzs_numstr", ["i32", "i64"], ["i32"]);
    m.startBody("qzs_numstr", ["i32", "i32", "i32", "i32", "i64"]);
    // sign: neg=0; if n<0 then neg=1, n=-n
    m.i32Const(0); m.localSet(4);
    m.localGet(1); m.i64Const(0n); m.i64LtS();
    m.ifBlock("void");
      m.i32Const(1); m.localSet(4);
      m.i64Const(0n); m.localGet(1); m.i64Sub(); m.localSet(1);
    m.end();
    m.localGet(1); m.i64Const(0xffff_ffffn); m.i64LeU();
    m.ifBlock("void");
      // ---- i32 path (hardware div/rem) ----
      m.localGet(1); m.i32WrapI64(); m.localSet(5);          // mag32
      m.i32Const(0); m.localSet(3);                          // count=0
      m.block("void"); m.loop("void");
        m.localGet(3); m.i32Const(1); m.i32Add(); m.localSet(3);
        m.localGet(5); m.i32Const(10); m.i32DivU(); m.localSet(5);
        m.localGet(5); m.i32Eqz(); m.brIf(1);
        m.br(0); m.end(); m.end();
      m.localGet(4); m.ifBlock("void");
        m.localGet(3); m.i32Const(1); m.i32Add(); m.localSet(3);   // the sign takes 1 digit
      m.end();
      m.localGet(0); m.i32Const(4); m.i32Add(); m.localGet(3); m.i32Add(); m.localSet(2);  // pos
      m.localGet(1); m.i32WrapI64(); m.localSet(5);          // refill mag32
      m.block("void"); m.loop("void");
        m.localGet(2); m.i32Const(1); m.i32Sub(); m.localSet(2);
        m.localGet(2); m.localGet(5); m.i32Const(10); m.i32RemU(); m.i32Const(0x30); m.i32Add(); m.i32Store8(0, 0);
        m.localGet(5); m.i32Const(10); m.i32DivU(); m.localSet(5);
        m.localGet(5); m.i32Eqz(); m.brIf(1);
        m.br(0); m.end(); m.end();
    m.else_();
      // ---- i64 path ----
      m.localGet(1); m.localSet(6);                          // nn64 = |n|
      m.i32Const(0); m.localSet(3);
      m.block("void"); m.loop("void");
        m.localGet(3); m.i32Const(1); m.i32Add(); m.localSet(3);
        m.localGet(6); m.i64Const(10n); m.i64DivU(); m.localSet(6);
        m.localGet(6); m.i64Eqz(); m.brIf(1);
        m.br(0); m.end(); m.end();
      m.localGet(4); m.ifBlock("void");
        m.localGet(3); m.i32Const(1); m.i32Add(); m.localSet(3);
      m.end();
      m.localGet(0); m.i32Const(4); m.i32Add(); m.localGet(3); m.i32Add(); m.localSet(2);
      m.localGet(1); m.localSet(6);
      m.block("void"); m.loop("void");
        m.localGet(2); m.i32Const(1); m.i32Sub(); m.localSet(2);
        m.localGet(2); m.localGet(6); m.i64Const(10n); m.i64RemU(); m.i32WrapI64(); m.i32Const(0x30); m.i32Add(); m.i32Store8(0, 0);
        m.localGet(6); m.i64Const(10n); m.i64DivU(); m.localSet(6);
        m.localGet(6); m.i64Eqz(); m.brIf(1);
        m.br(0); m.end(); m.end();
    m.end();
    // sign
    m.localGet(4); m.ifBlock("void");
      m.localGet(2); m.i32Const(1); m.i32Sub(); m.localSet(2);
      m.localGet(2); m.i32Const(0x2d); m.i32Store8(0, 0);
    m.end();
    m.localGet(0); m.localGet(3); m.i32Store(0, 0);       // [dest]=len
    m.localGet(0);
    m.endBody();

    // qzs_append(buf, src, addLen) -> i32 (append in place when at top-of-bump, otherwise allocate a copy)
    m.declareFunc("qzs_append", ["i32", "i32", "i32"], ["i32"]);
    m.startBody("qzs_append", ["i32", "i32", "i32", "i32", "i32"]);
    m.localGet(0); m.i32Load(2, 0); m.localSet(3);       // oldLen
    m.localGet(0); m.i32Const(4); m.i32Add(); m.localGet(3); m.i32Add();
    m.globalGet(0); m.i32Eq();                            // top?
    m.ifBlock("i32");
    emitBumpGrow(m, () => m.localGet(2));                 // bump+=addLen (traps on overrun)
    m.localGet(0); m.i32Const(4); m.i32Add(); m.localGet(3); m.i32Add();  // dest
    m.localGet(1); m.localGet(2); m.call("qzs_memcpy");
    m.localGet(0); m.localGet(3); m.localGet(2); m.i32Add(); m.i32Store(2, 0);
    m.localGet(0);
    m.else_();
    m.globalGet(0); m.localSet(4);                        // newBuf
    emitBumpGrow(m, () => { m.i32Const(4); m.localGet(3); m.i32Add(); m.localGet(2); m.i32Add(); });   // bump+=4+oldLen+addLen
    m.localGet(4); m.localGet(3); m.localGet(2); m.i32Add(); m.i32Store(2, 0);
    m.localGet(4); m.i32Const(4); m.i32Add(); m.localGet(0); m.i32Const(4); m.i32Add(); m.localGet(3); m.call("qzs_memcpy");
    m.localGet(4); m.i32Const(4); m.i32Add(); m.localGet(3); m.i32Add(); m.localGet(1); m.localGet(2); m.call("qzs_memcpy");
    m.localGet(4);
    m.end();
    m.endBody();

    // qzs_utf16len(off) -> i32: UTF-8 string ([byteLen:i32][utf8]) -> UTF-16 code unit count.
    // JS String.length is UTF-16 code units: ASCII/2-byte/3-byte lead bytes each +1, a 4-byte lead byte +1 extra (surrogate pair = 2 units),
    // continuation bytes (0x80-0xBF) +0. Previously .length returned the UTF-8 byte count -> a 2-char CJK string gave 6 (should be 2), an emoji gave 4 (should be 2).
    m.declareFunc("qzs_utf16len", ["i32"], ["i32"]);
    m.startBody("qzs_utf16len", ["i32", "i32", "i32", "i32", "i32"]);   // locals: 1=len 2=i 3=cnt 4=b
    m.localGet(0); m.i32Load(2, 0); m.localSet(1);               // byteLen
    m.i32Const(0); m.localSet(2);                                // i = 0
    m.i32Const(0); m.localSet(3);                                // cnt = 0
    m.block("void"); m.loop("void");
    m.localGet(2); m.localGet(1); m.i32GeU(); m.brIf(1);         // i >= len -> end
    m.localGet(0); m.i32Const(4); m.i32Add(); m.localGet(2); m.i32Add(); m.i32Load8U(0, 0); m.localSet(4);   // b
    m.localGet(4); m.i32Const(0x80); m.i32LtU();                 // b < 0x80
    m.localGet(4); m.i32Const(0xc0); m.i32GeU();                 // b >= 0xC0 (lead byte)
    m.i32Or();
    m.localGet(4); m.i32Const(0xf0); m.i32GeU();                 // 4-byte lead -> +1 (second surrogate unit)
    m.i32Add();
    m.localGet(3); m.i32Add(); m.localSet(3);                    // cnt += inc
    m.localGet(2); m.i32Const(1); m.i32Add(); m.localSet(2);     // i++
    m.br(0);
    m.end(); m.end();
    m.localGet(3);
    m.endBody();

    // qzs_indexof_ascii(hayOff:i32, needleOff:i32) -> i32: scan UTF-8 bytes for an ASCII literal needle,
    // returning the UTF-16 code unit index (surrogate pairs included) or -1. ASCII bytes never fall inside multi-byte continuation bytes, so byte comparison is safe;
    // the unit count before a match accumulates per UTF-8 lead byte (4-byte lead +2), the same rule as qzs_utf16len.
    m.declareFunc("qzs_indexof_ascii", ["i32", "i32"], ["i32"]);
    m.startBody("qzs_indexof_ascii", ["i32", "i32", "i32", "i32", "i32", "i32"]);
    // locals: 2=hayLen 3=needleLen 4=i 5=j 6=cnt 7=b
    m.localGet(0); m.i32Load(2, 0); m.localSet(2);
    m.localGet(1); m.i32Load(2, 0); m.localSet(3);
    m.localGet(3); m.i32Eqz(); m.ifBlock("void");
    m.i32Const(0); m.return_();
    m.end();
    m.localGet(3); m.localGet(2); m.i32GtU(); m.ifBlock("void");
    m.i32Const(-1); m.return_();
    m.end();
    m.i32Const(0); m.localSet(4);                                // i = 0
    m.i32Const(0); m.localSet(6);                                // cnt = 0 (UTF-16 code units before i)
    m.block("void"); m.loop("void");                             // outer: start i
    m.localGet(4); m.localGet(3); m.i32Add(); m.localGet(2); m.i32GtU(); m.brIf(1);
    m.i32Const(0); m.localSet(5);                                // j = 0
    m.block("void"); m.loop("void");                             // inner: needle byte comparison
    m.localGet(5); m.localGet(3); m.i32GeU(); m.brIf(1);
    m.localGet(0); m.i32Const(4); m.i32Add(); m.localGet(4); m.localGet(5); m.i32Add(); m.i32Add();
    m.i32Load8U(0, 0);
    m.localGet(1); m.i32Const(4); m.i32Add(); m.localGet(5); m.i32Add(); m.i32Load8U(0, 0);
    m.i32Ne(); m.brIf(1);
    m.localGet(5); m.i32Const(1); m.i32Add(); m.localSet(5);
    m.br(0);
    m.end(); m.end();
    m.localGet(5); m.localGet(3); m.i32Eq(); m.ifBlock("void");
    m.localGet(6); m.return_();
    m.end();
    m.localGet(0); m.i32Const(4); m.i32Add(); m.localGet(4); m.i32Add(); m.i32Load8U(0, 0); m.localSet(7);
    m.localGet(7); m.i32Const(0x80); m.i32LtU();
    m.localGet(7); m.i32Const(0xc0); m.i32GeU();
    m.i32Or();
    m.localGet(7); m.i32Const(0xf0); m.i32GeU();
    m.i32Add();
    m.localGet(6); m.i32Add(); m.localSet(6);
    m.localGet(4); m.i32Const(1); m.i32Add(); m.localSet(4);
    m.br(0);
    m.end(); m.end();
    m.i32Const(-1);
    m.endBody();
}

// num-array growth: qz_numarr_grow(base:i32, len:i32) -> i32 (new base).
// Layout [cap:i32][pad:i32][f64 data...], cap stored at base-8.
// cap==0 -> newCap=4; otherwise newCap=cap*2. Allocate newCap*8+8 from the bump heap, copy the old len*8 bytes, write the new cap.
function emitNumArrHelpers(m) {
    m.declareFunc("qz_numarr_grow", ["i32", "i32"], ["i32"]);
    m.startBody("qz_numarr_grow", ["i32", "i32", "i32", "i32", "i32", "i32"]);
    // 0=base 1=len 2=cap 3=newCap 4=total 5=newBase
    m.localGet(0); m.i32Const(8); m.i32Sub(); m.i32Load(2, 0); m.localSet(2);   // cap = [base-8]
    m.localGet(2); m.i32Eqz(); m.ifBlock("i32");
        m.i32Const(4);
    m.else_();
        m.localGet(2); m.i32Const(1); m.i32Shl();
    m.end();
    m.localSet(3);                                                              // newCap
    m.localGet(3); m.i32Const(3); m.i32Shl(); m.i32Const(8); m.i32Add();
    m.localSet(4);                                                              // total = newCap*8+8
    emitBumpAlloc(m, () => m.localGet(4));                                      // headerOff on stack
    m.i32Const(8); m.i32Add(); m.localSet(5);                                  // newBase = headerOff+8
    m.localGet(5); m.i32Const(8); m.i32Sub(); m.localGet(3); m.i32Store(2, 0); // [newBase-8]=newCap
    m.localGet(5); m.localGet(0); m.localGet(1); m.i32Const(3); m.i32Shl();
    m.call("qzs_memcpy");                                                       // memcpy(newBase, base, len*8)
    m.localGet(5);
    m.endBody();
}

// Detect num-array variables in a function body: const a: number[] = [] (empty-array init),
// afterwards used only for push/[i]/[i]=/.length. Returns Set<name>.
function numArrNames(f) {
    const decls = new Set();
    // number[] / boolean[] both use the same contiguous f64 block (bool stored as 0/1, see emitExpr True/False).
    const isNumArrType = (t) => t && ts.isArrayTypeNode(t) && t.elementType
        && (t.elementType.kind === ts.SyntaxKind.NumberKeyword || t.elementType.kind === ts.SyntaxKind.BooleanKeyword);
    const isEmptyArr = (e) => !!e && ts.isArrayLiteralExpression(e) && e.elements.length === 0;
    // Pure numeric-literal arrays (type annotation optional, e.g. const wire = [1, 2, 3]):
    // accept only numeric constants, so inferred arrays containing identifiers/strings are not mistaken for contiguous f64 blocks.
    const isNumLiteral = (e) => ts.isNumericLiteral(e)
        || (ts.isPrefixUnaryExpression(e) && (e.operator === ts.SyntaxKind.MinusToken || e.operator === ts.SyntaxKind.PlusToken)
            && ts.isNumericLiteral(e.operand));
    const isNumLitArr = (e) => !!e && ts.isArrayLiteralExpression(e)
        && e.elements.length > 0 && e.elements.every(isNumLiteral);
    const walk1 = (n) => {
        if (ts.isVariableDeclaration(n) && ts.isIdentifier(n.name)
            && ((isNumArrType(n.type) && isEmptyArr(n.initializer)) || isNumLitArr(n.initializer)))
            decls.add(n.name.text);
        if (ts.isFunctionDeclaration(n) || ts.isFunctionExpression(n) || ts.isArrowFunction(n)) return;
        ts.forEachChild(n, walk1);
    };
    if (f.body) walk1(f.body);
    const ok = new Set();
    for (const name of decls) {
        let safe = true;
        const walk2 = (n) => {
            if (!safe) return;
            if (ts.isVariableDeclaration(n) && ts.isIdentifier(n.name) && n.name.text === name) return;
            if (ts.isCallExpression(n) && ts.isPropertyAccessExpression(n.expression) && n.expression.name.text === "push"
                && ts.isIdentifier(n.expression.expression) && n.expression.expression.text === name) {
                for (const a of n.arguments) walk2(a); return;   // walk only the arguments, not the a.push receiver
            }
            if (ts.isElementAccessExpression(n) && ts.isIdentifier(n.expression) && n.expression.text === name) {
                walk2(n.argumentExpression); return;   // walk only the index expression, not a itself
            }
            if (ts.isPropertyAccessExpression(n) && ts.isIdentifier(n.expression) && n.expression.text === name
                && n.name.text === "length") return;
            if (ts.isBinaryExpression(n) && ts.isElementAccessExpression(n.left)
                && ts.isIdentifier(n.left.expression) && n.left.expression.text === name) {
                // a[i] = v / a[i] op= v: walk the index and the value, not a
                walk2(n.left.argumentExpression); walk2(n.right); return;
            }
            if (ts.isIdentifier(n) && n.text === name && !(n.parent && ts.isVariableDeclaration(n.parent) && n.parent.name === n)) {
                safe = false; return;
            }
            if (ts.isFunctionDeclaration(n) || ts.isFunctionExpression(n) || ts.isArrowFunction(n)) return;
            ts.forEachChild(n, walk2);
        };
        if (f.body) walk2(f.body);
        if (safe) ok.add(name);
    }
    return ok;
}
/* Function compile mode: all parameters number, returns number/void, and the body **contains only num-safe expressions**
 * -> "num" (f64 fast path). Any unsafe expression -> "tagged".
 * num emitExpr supports only: Identifier / NumericLiteral / BinaryExpression(arithmetic/logical/comparison) /
 * CallExpression(to a num function) / PrefixUnaryExpression(++/--/!) / PostfixUnaryExpression /
 * ConditionalExpression(ternary) / ParenthesizedExpression / assignment expressions.
 * Anything else (object/array/string literals, property/element access, templates, new, arrows, type assertions...) on the num path
 * makes emitExpr throw `unsupported expression` -- it must be detected at the funcMode stage and fall back to tagged.
 * This is not "performance over semantics" -- it is compiler **crash prevention**: without the fallback the result is a hard error, not slowness at runtime. */
function funcMode(f, argsFns, knownFns) {
    const rt = f.type;
    const rtOk = !rt || rt.kind === ts.SyntaxKind.NumberKeyword || rt.kind === ts.SyntaxKind.VoidKeyword;
    // Parameters must be "plain number + identifier + no default + not rest": defaults/rest need tagged (the f64 ABI has no undefined/arrays), and so does destructuring.
    const allNum = f.parameters.every(p => p.type && p.type.kind === ts.SyntaxKind.NumberKeyword
        && ts.isIdentifier(p.name) && !p.initializer && !p.dotDotDotToken);
    let unsafe = false;
    // Math.* one-arg builtins + num arrays (number[] uses push/[i]/[i]=/.length) -> num-safe.
    const MATH1 = new Set(["sqrt", "abs", "floor", "ceil", "trunc", "round"]);
    const isMath1 = (n) => ts.isPropertyAccessExpression(n) && ts.isIdentifier(n.expression)
        && n.expression.text === "Math" && MATH1.has(n.name.text);
    const isMathPow = (n) => ts.isPropertyAccessExpression(n) && ts.isIdentifier(n.expression)
        && n.expression.text === "Math" && n.name.text === "pow";
    const numArrs = numArrNames(f);   // Set<name>: num array variables
    const isNumArrPA = (n) => ts.isPropertyAccessExpression(n) && ts.isIdentifier(n.expression)
        && numArrs.has(n.expression.text) && (n.name.text === "length" || n.name.text === "push");
    const isNumArrEA = (n) => ts.isElementAccessExpression(n) && ts.isIdentifier(n.expression)
        && numArrs.has(n.expression.text);
    const isNumArrEmpty = (n) => !!n && ts.isArrayLiteralExpression(n) && n.elements.length === 0;
    const isNumArrLit = (n) => !!n && ts.isArrayLiteralExpression(n) && n.elements.length > 0
        && n.elements.every(e => ts.isNumericLiteral(e)
            || (ts.isPrefixUnaryExpression(e) && (e.operator === ts.SyntaxKind.MinusToken || e.operator === ts.SyntaxKind.PlusToken)
                && ts.isNumericLiteral(e.operand)));
    // Zero-parameter arrow ((): number => { num-safe body }) -> inlinable, not counted as unsafe.
    // Restriction: the body contains only num-safe expressions; a block body only returns at the last statement (no early return).
    const isInlineArrow = (n) => {
        if (!ts.isArrowFunction(n) || n.parameters.length !== 0) return false;
        if (!n.type || n.type.kind !== ts.SyntaxKind.NumberKeyword) return false;
        let safe = true, retCount = 0;
        const cb = (bn) => {
            if (!safe || bn === n) { ts.forEachChild(bn, cb); return; }
            if (isMath1(bn) || isMathPow(bn)) { ts.forEachChild(bn, cb); return; }
            if (isNumArrPA(bn) || isNumArrEA(bn) || isNumArrEmpty(bn)) { ts.forEachChild(bn, cb); return; }
            if (ts.isReturnStatement(bn)) retCount++;
            if (ts.isArrowFunction(bn) || ts.isFunctionExpression(bn) || ts.isNewExpression(bn)
                || ts.isPropertyAccessExpression(bn) || ts.isElementAccessExpression(bn)
                || ts.isObjectLiteralExpression(bn) || ts.isArrayLiteralExpression(bn)
                || ts.isTemplateExpression(bn) || ts.isSpreadElement(bn) || ts.isTaggedTemplateExpression(bn)
                || ts.isClassExpression(bn) || ts.isAwaitExpression(bn) || ts.isYieldExpression(bn)
                || ts.isStringLiteral(bn) || ts.isNoSubstitutionTemplateLiteral(bn)
                || ts.isTypeOfExpression(bn) || ts.isVoidExpression(bn) || ts.isDeleteExpression(bn)
                || (ts.isBinaryExpression(bn) && bn.operatorToken.kind === ts.SyntaxKind.InstanceOfKeyword))
                { safe = false; return; }
            ts.forEachChild(bn, cb);
        };
        cb(n);
        if (ts.isBlock(n.body)) {
            const stmts = n.body.statements;
            if (retCount !== 1 || !stmts.length || !ts.isReturnStatement(stmts[stmts.length - 1])) safe = false;
        } else { if (retCount !== 0) safe = false; }
        return safe;
    };
    /* Names declared as inlinable zero-arg arrows (same criterion as Emitter._probeInlineArrows). The num path
     * inlines the body for such calls, so they count as safe; any other called identifier = a function-value call, and the num channel has no call_value. */
    const inlineNames = new Set();
    if (f.body) {
        const collectInline = (n) => {
            if (ts.isVariableDeclaration(n) && ts.isIdentifier(n.name) && n.initializer
                && ts.isArrowFunction(n.initializer) && isInlineArrow(n.initializer)) inlineNames.add(n.name.text);
            if (ts.isArrowFunction(n) || ts.isFunctionDeclaration(n) || ts.isFunctionExpression(n)) return;
            ts.forEachChild(n, collectInline);
        };
        collectInline(f.body);
    }
    const walk = (n) => {
        if (n === f) { ts.forEachChild(n, walk); return; }
        // Initializing a numeric-literal array is table-building code for a contiguous f64 block, emitted specially by emitStmt.
        if (ts.isVariableDeclaration(n) && ts.isIdentifier(n.name) && numArrs.has(n.name.text)
            && isNumArrLit(n.initializer)) return;
        /* `arguments` and "calls to functions that need arguments" only have the tagged channel:
         * num mode has no full arguments array (no __args provider), and the callee entry sentinel traps.
         * So both kinds of function degrade to tagged; the same applies to their callers (otherwise a direct call site cannot write __args). */
        if (ts.isIdentifier(n) && n.text === "arguments") unsafe = true;
        if (argsFns && ts.isCallExpression(n) && ts.isIdentifier(n.expression) && argsFns.has(n.expression.text)) unsafe = true;
        /* When the call target is not a "statically known num direct callee" -> tagged. Criterion: beyond top-level functions / inline arrows /
         * Math.* / num array push, a called identifier is a **function-value call** (the call_value channel).
         * Previously unchecked -> the num path emitted `call <identifier>` by name: `const h = g; h(3)` crashed hard at compile time with
         * "call undefined", when it should have been tagged (function as value). */
        if (ts.isCallExpression(n) && ts.isIdentifier(n.expression)) {
            const cn = n.expression.text;
            if (!(numArrs.has(cn) || inlineNames.has(cn) || (knownFns && knownFns.has(cn)))) unsafe = true;
        }
        if (isMath1(n) || isMathPow(n)) { ts.forEachChild(n, walk); return; }
        if (isNumArrPA(n) || isNumArrEA(n) || isNumArrEmpty(n)) { ts.forEachChild(n, walk); return; }
        if (isInlineArrow(n)) { ts.forEachChild(n, walk); return; }
        if (ts.isArrowFunction(n) || ts.isFunctionExpression(n) || ts.isNewExpression(n)
            || ts.isPropertyAccessExpression(n) || ts.isElementAccessExpression(n)
            || ts.isObjectLiteralExpression(n) || ts.isArrayLiteralExpression(n)
            || ts.isTemplateExpression(n)
            || ts.isSpreadElement(n) || ts.isTaggedTemplateExpression(n)
            || ts.isClassExpression(n) || ts.isAwaitExpression(n) || ts.isYieldExpression(n)
            || ts.isStringLiteral(n) || ts.isNoSubstitutionTemplateLiteral(n)
            || ts.isTypeOfExpression(n) || ts.isVoidExpression(n) || ts.isDeleteExpression(n)
            || (ts.isBinaryExpression(n) && n.operatorToken.kind === ts.SyntaxKind.InstanceOfKeyword)
            || ts.isTryStatement(n))   // num mode's emitBlock does not support try/catch/finally (previously mis-selected as num -> loud compile-time rejection of valid code)
            unsafe = true;   // Note: as / x! / satisfies are pure type-level constructs (erased identically by emit), so they are not listed
        ts.forEachChild(n, walk);
    };
    if (f.body) walk(f);
    return (allNum && rtOk && !unsafe && (f.parameters.length > 0 || (rt && rt.kind === ts.SyntaxKind.NumberKeyword))) ? "num" : "tagged";
}

/* ── M7: AST auto-analysis — AOT target identification ──────────────
 * Counts arithmetic vs tagged ops + loop density per function.
 * Returns { arithOps, taggedOps, arithRatio, loopScore, aot }.
 * aot = true → function benefits from AOT (wasm); false → leave in interp.
 * See M7_DESIGN.md for classification rules + threshold rationale. */
const ARITH_BINOPS = new Set([
    ts.SyntaxKind.PlusToken, ts.SyntaxKind.MinusToken, ts.SyntaxKind.AsteriskToken,
    ts.SyntaxKind.SlashToken, ts.SyntaxKind.PercentToken, ts.SyntaxKind.AsteriskAsteriskToken,
    ts.SyntaxKind.BarToken, ts.SyntaxKind.AmpersandToken, ts.SyntaxKind.CaretToken,
    ts.SyntaxKind.LessThanLessThanToken, ts.SyntaxKind.GreaterThanGreaterThanToken,
    ts.SyntaxKind.GreaterThanGreaterThanGreaterThanToken,
]);
const ARITH_COMPOUND = new Set([
    ts.SyntaxKind.PlusEqualsToken, ts.SyntaxKind.MinusEqualsToken, ts.SyntaxKind.AsteriskEqualsToken,
    ts.SyntaxKind.SlashEqualsToken, ts.SyntaxKind.PercentEqualsToken, ts.SyntaxKind.AsteriskAsteriskEqualsToken,
    ts.SyntaxKind.BarEqualsToken, ts.SyntaxKind.AmpersandEqualsToken, ts.SyntaxKind.CaretEqualsToken,
    ts.SyntaxKind.LessThanLessThanEqualsToken, ts.SyntaxKind.GreaterThanGreaterThanEqualsToken,
    ts.SyntaxKind.GreaterThanGreaterThanGreaterThanEqualsToken,
]);
const MATH_FNS = new Set(["sqrt","abs","floor","ceil","trunc","round","pow","min","max",
    "log","log2","log10","exp","sin","cos","tan","asin","acos","atan","atan2",
    "sign","cbrt","hypot","fround","clz32","random"]);
const BUILTIN_GLOBAL_MEMBERS = new Set(["JSON","Object","Array","String","Number","Boolean",
    "Math","Reflect","parseInt","parseFloat","isNaN","isFinite"]);

function aotWorthiness(f) {
    let arith = 0, tagged = 0, loopCount = 0, maxDepth = 0;

    const isStringOperand = (n) => n && (
        ts.isStringLiteral(n) || ts.isNoSubstitutionTemplateLiteral(n) ||
        ts.isTemplateExpression(n));

    const walk = (n, depth) => {
        if (!n) return;
        // Loop tracking
        const isLoop = ts.isForStatement(n) || ts.isWhileStatement(n) || ts.isDoStatement(n) ||
            ts.isForOfStatement(n) || ts.isForInStatement(n);
        if (isLoop) { loopCount++; maxDepth = Math.max(maxDepth, depth); }

        // Arithmetic ops
        if (ts.isBinaryExpression(n)) {
            // + with string operand → tagged (string concat), else arithmetic
            if (n.operatorToken.kind === ts.SyntaxKind.PlusToken &&
                (isStringOperand(n.left) || isStringOperand(n.right))) {
                tagged++;
            } else if (ARITH_BINOPS.has(n.operatorToken.kind)) {
                arith++;
            }
        }
        if (ts.isAssignmentExpression(n) && ARITH_COMPOUND.has(n.operatorToken.kind)) {
            arith++;
        }
        // ++x --x (prefix) / x++ x-- (postfix)
        if (ts.isPrefixUnaryExpression(n) && (n.operator === ts.SyntaxKind.PlusPlusToken ||
            n.operator === ts.SyntaxKind.MinusMinusToken)) arith++;
        if (ts.isPostfixUnaryExpression(n)) arith++;
        // Unary - + ~ (numeric, NOT typeof/void/delete/!)
        if (ts.isPrefixUnaryExpression(n) && (n.operator === ts.SyntaxKind.MinusToken ||
            n.operator === ts.SyntaxKind.PlusToken || n.operator === ts.SyntaxKind.TildeToken)) {
            arith++;
        }
        if (ts.isCallExpression(n) && ts.isPropertyAccessExpression(n.expression) &&
            ts.isIdentifier(n.expression.expression) && n.expression.expression.text === "Math" &&
            MATH_FNS.has(n.expression.name.text)) {
            arith++;
        }
        if (ts.isNumericLiteral(n)) arith += 0.5;

        // Tagged ops
        if (ts.isPropertyAccessExpression(n)) {
            // Math.* handled above as arith; .length/.push on num[] handled by funcMode
            // — here conservatively count as tagged unless Math.*
            if (!(ts.isIdentifier(n.expression) && n.expression.text === "Math")) tagged++;
        }
        if (ts.isElementAccessExpression(n)) tagged++;
        if (ts.isObjectLiteralExpression(n)) tagged++;
        if (ts.isArrayLiteralExpression(n) && n.elements.length > 0) tagged++;
        if (ts.isStringLiteral(n) || ts.isNoSubstitutionTemplateLiteral(n) ||
            ts.isTemplateExpression(n)) tagged++;
        if (ts.isNewExpression(n)) tagged++;
        if (ts.isTypeOfExpression(n)) tagged++;
        // Method calls: x.method(...) where x is not Math/global
        if (ts.isCallExpression(n) && ts.isPropertyAccessExpression(n.expression)) {
            const obj = n.expression.expression;
            if (!(ts.isIdentifier(obj) && BUILTIN_GLOBAL_MEMBERS.has(obj.text))) tagged++;
        }
        // Builtin global member calls: JSON.parse/Object.keys/...
        if (ts.isCallExpression(n) && ts.isPropertyAccessExpression(n.expression) &&
            ts.isIdentifier(n.expression.expression) && BUILTIN_GLOBAL_MEMBERS.has(n.expression.expression.text)) {
            tagged++;
        }

        ts.forEachChild(n, (c) => walk(c, isLoop ? depth + 1 : depth));
    };

    if (f.body) walk(f.body, 1);

    const total = arith + tagged;
    const arithRatio = total > 0 ? arith / total : 0;
    const loopScore = loopCount + maxDepth * 2;
    const aot = arithRatio >= 0.5 && loopScore >= 1;
    return { arithOps: arith, taggedOps: tagged, arithRatio: +arithRatio.toFixed(3), loopScore, aot };
}


// split an f64 bit pattern (for i64ConstBits): [lo, hi]
const _fbuf = Buffer.alloc(8);
function f64Bits(v) { _fbuf.writeDoubleLE(v); return [_fbuf.readUInt32LE(0), _fbuf.readUInt32LE(4)]; }

module.exports = { f64Bits, STR_TAG_HI, ARR_TAG_HI, RC_HDR, K_PLAIN, K_POJO, K_ARR, SCRATCH, STR_BASE, STR_BUMP, INMOD_HOST_LIMIT, INMOD_STR_BUMP, INMOD_TABLE_CAP, INMOD_TABLE_RESERVE, INMOD_STR_BASE, INMOD_PAGES, memLayout, emitBumpGrow, emitBumpAlloc, emitBumpSet, emitMemHelpers, emitStringHelpers, emitNumArrHelpers, numArrNames, funcMode, aotWorthiness };
