"use strict";
module.exports = String.raw`(async function () {
    const wasmName = __QZC_WASM_NAME__;
    const utf8 = new TextEncoder();
    const decoder = new TextDecoder();
    let memory = null;
    let nextOp = 1;
    const pending = new Map();
    const completed = [];

    function readCString(ptr) {
        const bytes = new Uint8Array(memory.buffer, ptr);
        let end = 0;
        while (end < bytes.length && bytes[end] !== 0) end++;
        return decoder.decode(bytes.subarray(0, end));
    }

    // sqlite bridge: handle -> host qzjs native connection (internal convention, no ABI promise).
    const sqliteDbs = new Map();
    let nextSqliteDb = 1;

    const qzHost = {
        sqlite_open(ptr, len) {
            const path = decoder.decode(new Uint8Array(memory.buffer, ptr, len));
            const db = globalThis.sqlite.open(path);
            const handle = nextSqliteDb++;
            sqliteDbs.set(handle, db);
            return handle;
        },
        sqlite_call(db, op, sqlPtr, sqlLen, paramsPtr, paramsLen, outPtr, outCap) {
            const sql = decoder.decode(new Uint8Array(memory.buffer, sqlPtr, sqlLen));
            const params = paramsLen > 0
                ? JSON.parse(decoder.decode(new Uint8Array(memory.buffer, paramsPtr, paramsLen)))
                : [];
            let payload;
            try {
                const conn = sqliteDbs.get(db);
                if (!conn) throw new Error("sqlite: unknown database handle " + db);
                if (op === 0) { conn.exec(sql); payload = { ok: true, value: null }; }
                else if (op === 1) payload = { ok: true, value: conn.run(sql, params) };
                else if (op === 2) { const row = conn.get(sql, params); payload = { ok: true, value: row === undefined ? null : row }; }
                else if (op === 3) payload = { ok: true, value: conn.all(sql, params) };
                else throw new Error("sqlite: unknown op " + op);
            } catch (e) {
                payload = { ok: false, error: String((e && e.message) || e) };
            }
            const text = utf8.encode(JSON.stringify(payload));
            if (text.length > outCap) return -text.length;
            new Uint8Array(memory.buffer, outPtr, text.length).set(text);
            return text.length;
        },
        sqlite_close(db) {
            const conn = sqliteDbs.get(db);
            if (!conn) return;
            sqliteDbs.delete(db);
            try { conn.close(); } catch (_) { /* an already-closed handle does not error again */ }
        },
        fs_read(ptr, len) {
            const path = decoder.decode(new Uint8Array(memory.buffer, ptr, len));
            const id = nextOp++;
            pending.set(id, globalThis.qzjs.fs.readFileBinary(path).then(
                data => {
                    pending.delete(id);
                    completed.push({ id, status: 0, data: new Uint8Array(data) });
                },
                error => {
                    pending.delete(id);
                    completed.push({ id, status: 1, data: utf8.encode(String(error && error.message || error)) });
                }
            ));
            return id;
        },
        fs_read_sync(ptr, len, out, cap) {
            const path = decoder.decode(new Uint8Array(memory.buffer, ptr, len));
            const data = utf8.encode(globalThis.qzjs.fs.readFileSync(path));
            if (cap > 0) new Uint8Array(memory.buffer, out, cap).set(data.subarray(0, cap));
            return data.length;
        },
        post_message(ptr, len) {
            const text = decoder.decode(new Uint8Array(memory.buffer, ptr, len));
            globalThis.postMessage(JSON.parse(text));
            return 0;
        },
        drain(ptr, max) {
            // One chunk per call: the guest pulls into a 512-byte buffer, so a
            // larger read is split. A negative length marks a continuation
            // chunk; the guest reassembles by op id and the last chunk carries
            // the real length.
            const event = completed[0];
            if (!event) return 0;
            const data = event.data || new Uint8Array();
            const offset = event.offset || 0;
            const count = Math.min(data.length - offset, Math.max(0, max - 12));
            const more = offset + count < data.length;
            if (more && count === 0) return 0;
            const view = new DataView(memory.buffer);
            view.setInt32(ptr, event.id, true);
            view.setInt32(ptr + 4, event.status, true);
            view.setInt32(ptr + 8, more ? -count : count, true);
            new Uint8Array(memory.buffer, ptr + 12, count).set(data.subarray(offset, offset + count));
            if (more) event.offset = offset + count;
            else completed.shift();
            return 12 + count;
        },
        clock_time_get(_clock, _precision, ptr) {
            new DataView(memory.buffer).setBigUint64(ptr, BigInt(Date.now()) * 1000000n, true);
            return 0;
        },
        fd_close(_fd) { return 0; },
        fd_write(fd, iovs, count, written) {
            const view = new DataView(memory.buffer);
            let size = 0;
            for (let i = 0; i < count; i++) size += view.getUint32(iovs + i * 8 + 4, true);
            const out = new Uint8Array(size);
            let at = 0;
            for (let i = 0; i < count; i++) {
                const ptr = view.getUint32(iovs + i * 8, true);
                const len = view.getUint32(iovs + i * 8 + 4, true);
                out.set(new Uint8Array(memory.buffer, ptr, len), at);
                at += len;
            }
            let text = decoder.decode(out);
            if (text.endsWith("\n")) text = text.slice(0, -1);
            if (fd === 2) console.error(text);
            else console.log(text);
            view.setUint32(written, size, true);
            return 0;
        },
        fd_seek(_fd, offset, _whence, out) {
            new DataView(memory.buffer).setBigInt64(out, offset, true);
            return 0;
        },
        fd_fdstat_get(fd, out) {
            // __wasi_fdstat_t is 24 bytes (1 + 2 + 8 + 8, aligned to 8).
            // Writing 64 bytes here silently corrupts guest memory.
            const bytes = new Uint8Array(memory.buffer, out, 24);
            bytes.fill(0);
            const view = new DataView(memory.buffer);
            view.setUint8(out, fd <= 2 ? 2 : 4, true);
            view.setBigUint64(out + 8, 0xffffffffffffffffn, true);
            view.setBigUint64(out + 16, 0xffffffffffffffffn, true);
            return 0;
        },
    };

    function uleb(bytes, state) {
        let value = 0;
        let shift = 0;
        for (;;) {
            if (state.at >= bytes.length) throw new Error("qzc.meta: truncated wasm");
            const b = bytes[state.at++];
            value += (b & 0x7f) * (2 ** shift);
            if (!(b & 0x80)) return value;
            shift += 7;
        }
    }

    function readMeta(bytes) {
        const state = { at: 8 };
        while (state.at < bytes.length) {
            const id = bytes[state.at++];
            const size = uleb(bytes, state);
            const end = state.at + size;
            if (id === 0) {
                const nameLen = uleb(bytes, state);
                const name = decoder.decode(bytes.subarray(state.at, state.at + nameLen));
                state.at += nameLen;
                if (name === "qzc.meta")
                    return { meta: JSON.parse(decoder.decode(bytes.subarray(state.at, end))),
                             metaStart: state.at, metaEnd: end };
            }
            state.at = end;
        }
        throw new Error("qzc.meta section is missing");
    }

    const bytes = new Uint8Array(await globalThis.qzjs.fs.readFileBinary(wasmName));
    const aotName = String(wasmName).replace(/\.wasm$/, ".aot");
    let aotBytes = null;
    try { aotBytes = await globalThis.qzjs.fs.readFileBinary(aotName); } catch (_) { /* no sibling AOT: pure wasm path */ }
    const parsed = readMeta(bytes);
    const meta = parsed.meta;
    if (meta.format !== "qzc.meta" || meta.version !== 1) throw new Error("unsupported qzc.meta version");
    if (meta.contentHash) {
        if (!globalThis.crypto || !globalThis.crypto.subtle)
            throw new Error("qzc.meta content hash verification requires Web Crypto");
        // qzc hashes the complete wasm with contentHash set to 64 zeros;
        // reconstruct that exact byte sequence from the emitted section.
        const verify = new Uint8Array(bytes);
        const marker = utf8.encode('"contentHash":"');
        let at = parsed.metaStart;
        let found = false;
        for (; at + marker.length + 64 <= parsed.metaEnd; at++) {
            let match = true;
            for (let i = 0; i < marker.length; i++) {
                if (verify[at + i] !== marker[i]) { match = false; break; }
            }
            if (match) { found = true; break; }
        }
        if (!found) throw new Error("qzc.meta contentHash field is malformed");
        for (let i = 0; i < 64; i++) verify[at + marker.length + i] = 0x30;
        const digest = new Uint8Array(await globalThis.crypto.subtle.digest("SHA-256", verify));
        const actual = Array.from(digest, byte => byte.toString(16).padStart(2, "0")).join("");
        const expected = String(meta.contentHash).replace(/^sha256:/, "");
        if (actual !== expected) throw new Error("qzc.meta content hash mismatch");
    }
    let instantiated;
    if (aotBytes && aotBytes.byteLength) {
        if (globalThis.env && globalThis.env.QZC_TRACE_AOT)
            console.error("qzc: using sibling AOT");
        instantiated = await WebAssembly.instantiate(bytes, { qz_host: qzHost }, { aot: aotBytes });
    } else {
        instantiated = await WebAssembly.instantiate(bytes, { qz_host: qzHost });
    }
    const instance = instantiated && instantiated.instance ? instantiated.instance : instantiated;
    const ex = instance.exports;
    memory = ex.memory;
    const rt = ex.qz_create(0, 0);
    if (!rt) throw new Error("qz_create failed");

    // JS number -> wasm-side tagged value: the i64 is the float64 bit pattern (JS_NAN_BOXING), not the integer itself.
    const numBits = new Float64Array(1), numInt = new BigInt64Array(numBits.buffer);
    function fromJSNumber(n) { numBits[0] = n; return numInt[0]; }

    function alloc(size) {
        const ptr = ex.alloc(size);
        if (!ptr) throw new Error("guest allocation failed");
        return ptr;
    }

    function writeStrings(names) {
        const blobs = names.map(name => utf8.encode(name));
        const table = 4 + blobs.length * 8;
        const base = alloc(table + blobs.reduce((n, b) => n + b.length, 0) + 16);
        const view = new DataView(memory.buffer);
        view.setUint32(base, blobs.length, true);
        let cur = base + table;
        blobs.forEach((blob, i) => {
            view.setUint32(base + 4 + i * 8, cur, true);
            view.setUint32(base + 8 + i * 8, blob.length, true);
            new Uint8Array(memory.buffer, cur, blob.length).set(blob);
            cur += blob.length;
        });
        ex.__set_strtab(base);
        return base;
    }

    function setStrings(names) {
        if (!names || !names.length) return;
        writeStrings(names);
    }

    function errorText(handle) {
        try {
            const u = BigInt.asUintN(64, BigInt(handle));
            if (Number(u >> 48n) === 0x7FFA) return readGuestString(handle);
            if (Number(u >> 48n) === 0x7FFD || Number(u >> 48n) === 0x7FF9) {
                // Host-carried object (e.g. a thrown Error): the guest's ToString gives "Error: ...".
                const text = ex.to_string(handle);
                if (Number(BigInt.asUintN(64, BigInt(text)) >> 48n) === 0x7FFA) return readGuestString(text);
            }
            return "handle 0x" + u.toString(16);
        } catch (e) { return String(e); }
    }

    // String handle returned by the guest: 0x7FFA|off, memory [len:u32][utf8]
    function readGuestString(handle) {
        const u = BigInt.asUintN(64, BigInt(handle));
        const off = Number(u & 0xFFFFFFFFn);
        const view = new DataView(memory.buffer);
        const len = view.getUint32(off, true);
        return decoder.decode(new Uint8Array(memory.buffer, off + 4, len));
    }

    function setFields(fields) {
        if (!fields || !fields.length) return;
        const blobs = fields.map(name => utf8.encode(name));
        const table = 4 + blobs.length * 8;
        const base = alloc(table + blobs.reduce((n, b) => n + b.length, 0) + 16);
        const view = new DataView(memory.buffer);
        view.setUint32(base, blobs.length, true);
        let cur = base + table;
        blobs.forEach((blob, i) => {
            view.setUint32(base + 4 + i * 8, cur, true);
            view.setUint32(base + 8 + i * 8, blob.length, true);
            new Uint8Array(memory.buffer, cur, blob.length).set(blob);
            cur += blob.length;
        });
        ex.__set_fields(base);
    }

    function setClasses(classes) {
        if (!classes || !classes.length) return;
        const items = classes.map(c => {
            const methods = Object.values(c.methods || {});
            const statics = Object.values(c.staticMethods || {});
            const accNames = [...new Set([...Object.keys(c.getters || {}), ...Object.keys(c.setters || {})])];
            const accessors = accNames.map(name => ({
                nameStrId: ((c.getters || {})[name] || (c.setters || {})[name]).nameStrId,
                getSlot: (c.getters || {})[name] ? (c.getters[name]).slot : -1,
                setSlot: (c.setters || {})[name] ? (c.setters[name]).slot : -1,
            }));
            const saNames = [...new Set([...Object.keys(c.staticGetters || {}), ...Object.keys(c.staticSetters || {})])];
            const staticAccessors = saNames.map(name => ({
                nameStrId: ((c.staticGetters || {})[name] || (c.staticSetters || {})[name]).nameStrId,
                getSlot: (c.staticGetters || {})[name] ? (c.staticGetters[name]).slot : -1,
                setSlot: (c.staticSetters || {})[name] ? (c.staticSetters[name]).slot : -1,
            }));
            const staticFields = (c.staticFieldOrder && c.staticFieldOrder.length
                ? c.staticFieldOrder.map(id => ({ nameStrId: id }))
                : Object.values(c.staticFields || {}).map(f => ({ nameStrId: f.nameStrId })));
            const staticOrder = (c.staticOrder || []).map(id => ({ nameStrId: id }));
            return {
                c, methods, statics, accessors, staticAccessors, staticFields, staticOrder,
                bytes: 52 + methods.length * 16 + statics.length * 12 + accessors.length * 12 + staticAccessors.length * 12 + staticFields.length * 4 + staticOrder.length * 4,
            };
        });
        const indexSize = 4 + items.length * 4;
        const base = alloc(indexSize + items.reduce((n, item) => n + item.bytes, 0) + 16);
        const view = new DataView(memory.buffer);
        view.setUint32(base, items.length, true);
        let cur = base + indexSize;
        items.forEach((item, i) => {
            view.setUint32(base + 4 + i * 4, cur, true);
            const c = item.c;
            view.setUint32(cur, c.id, true);
            view.setInt32(cur + 4, c.parent == null ? -1 : c.parent, true);
            view.setInt32(cur + 8, c.size || 0, true);
            view.setInt32(cur + 12, c.ctorSlot == null ? -1 : c.ctorSlot, true);
            view.setUint32(cur + 16, item.methods.length, true);
            view.setUint32(cur + 20, item.statics.length, true);
            view.setUint32(cur + 24, item.accessors.length, true);
            view.setUint32(cur + 28, item.staticAccessors.length, true);
            view.setUint32(cur + 32, item.staticFields.length, true);
            view.setInt32(cur + 36, c.builtinParentStrId ?? -1, true);
            view.setInt32(cur + 40, c.nameStrId ?? -1, true);
            view.setInt32(cur + 44, c.ctorLen ?? 0, true);
            view.setUint32(cur + 48, item.staticOrder.length, true);
            let out = cur + 52;
            for (const method of item.methods) {
                view.setUint32(out, method.nameStrId, true);
                view.setInt32(out + 4, method.slot, true);
                view.setInt32(out + 8, method.n, true);
                view.setInt8(out + 12, method.rest ? 1 : 0);
                out += 16;
            }
            for (const method of item.statics) {
                view.setUint32(out, method.nameStrId, true);
                view.setInt32(out + 4, method.slot, true);
                view.setInt32(out + 8, method.n, true);
                out += 12;
            }
            for (const accessor of item.accessors) {
                view.setUint32(out, accessor.nameStrId, true);
                view.setInt32(out + 4, accessor.getSlot, true);
                view.setInt32(out + 8, accessor.setSlot, true);
                out += 12;
            }
            for (const accessor of item.staticAccessors) {
                view.setUint32(out, accessor.nameStrId, true);
                view.setInt32(out + 4, accessor.getSlot, true);
                view.setInt32(out + 8, accessor.setSlot, true);
                out += 12;
            }
            for (const field of item.staticFields) {
                view.setUint32(out, field.nameStrId, true);
                out += 4;
            }
            for (const order of item.staticOrder) {
                view.setUint32(out, order.nameStrId, true);
                out += 4;
            }
            cur += item.bytes;
        });
        ex.__set_clsmeta(base);
    }

    function setLambdaSynth(lambdas, slots) {
        if (!lambdas || !slots || !slots.length) return;
        const byName = new Map(Object.values(lambdas).filter(Boolean).map(m => [m.name, m]));
        const rows = [];
        for (const [name, slot] of slots) {
            const item = byName.get(name.replace(/\$t$/, ""));
            if (!item) continue;
            const nameBytes = utf8.encode(item.displayName || "");
            const srcBytes = utf8.encode(item.src || "");
            const fnLen = item.fnLen !== undefined ? item.fnLen
                : Math.max(0, item.n - (item.synthThis ? 1 : 0) - (item.rest ? 1 : 0));
            rows.push({ slot, item, nameBytes, srcBytes, fnLen });
        }
        if (!rows.length) return;
        const nameTotal = rows.reduce((a, r) => a + r.nameBytes.length, 0);
        const srcTotal = rows.reduce((a, r) => a + r.srcBytes.length, 0);
        const base = alloc(8 + rows.length * 36 + nameTotal + srcTotal + 8);
        const view = new DataView(memory.buffer);
        view.setInt32(base, 0, true);
        view.setInt32(base + 4, rows.length, true);
        const rowStart = base + 8;
        const nameStart = rowStart + rows.length * 36;
        const srcStart = nameStart + nameTotal;
        let nameOff = 0, srcOff = 0;
        rows.forEach((r, i) => {
            const ro = rowStart + i * 36;
            view.setInt32(ro, r.slot, true);
            view.setInt32(ro + 4, r.item.synthThis ? 1 : 0, true);
            view.setInt32(ro + 8, r.item.n, true);
            view.setInt32(ro + 12, r.item.rest ? 1 : 0, true);
            view.setInt32(ro + 16, r.fnLen, true);
            view.setInt32(ro + 20, nameStart + nameOff, true);
            view.setInt32(ro + 24, r.nameBytes.length, true);
            view.setInt32(ro + 28, srcStart + srcOff, true);
            view.setInt32(ro + 32, r.srcBytes.length, true);
            if (r.nameBytes.length) new Uint8Array(memory.buffer, nameStart + nameOff, r.nameBytes.length).set(r.nameBytes);
            if (r.srcBytes.length) new Uint8Array(memory.buffer, srcStart + srcOff, r.srcBytes.length).set(r.srcBytes);
            nameOff += r.nameBytes.length;
            srcOff += r.srcBytes.length;
        });
        ex.__set_lamsynth(base, rows.length);
    }

    function decodeBase64(text) {
        const alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        const clean = text.replace(/[\s=]/g, "");
        const out = new Uint8Array((clean.length * 3) >> 2);
        let at = 0, bits = 0, acc = 0;
        for (let i = 0; i < clean.length; i++) {
            const v = alphabet.indexOf(clean[i]);
            if (v < 0) throw new Error("invalid qzc bytecode");
            acc = (acc << 6) | v;
            bits += 6;
            if (bits >= 8) { bits -= 8; out[at++] = (acc >> bits) & 0xff; }
        }
        return out.subarray(0, at);
    }

    function evalGuestBytecode(encoded) {
        const data = decodeBase64(encoded);
        const ptr = alloc(data.length);
        new Uint8Array(memory.buffer, ptr, data.length).set(data);
        const rc = ex.qz_eval_bytecode(rt, ptr, data.length);
        if (rc !== 0) throw new Error("guest bytecode evaluation failed");
    }

    try {
        setStrings(meta.strings);
        setFields(meta.fields);
        setClasses(meta.classes);
        setLambdaSynth(meta.lambdas, meta.trampSlots);
        if (meta.interpBc) evalGuestBytecode(meta.interpBc);
        else if ((meta.interpNames || []).length) throw new Error("qzc.meta has interp names but no interpBc");
        if (typeof ex.__module_init === "function") {
            ex.__module_init();
            if (typeof ex.__take_err === "function" && BigInt(ex.__take_err()) !== 0n)
                throw new Error("module initialization failed");
        }
        if (ex.__bump_reset) ex.__bump_reset();
        // entry is optional: a module without main only initializes; the host calls the exported handlers for events.
        const entryMeta = meta.entry ? (meta.funcs || []).find(f => f.name === meta.entry) : null;
        if (meta.entry && !entryMeta) throw new Error("entry metadata is missing");
        if (entryMeta && entryMeta.mode === "interp") {
            if (!meta.entryBc) throw new Error("qzc.meta has an interp entry but no entryBc");
            evalGuestBytecode(meta.entryBc);
        } else if (entryMeta) ex[meta.entry]();
        // An uncaught error from the entry lands in the guest's __err: unchecked, it exits normally as if nothing happened.
        if (typeof ex.__take_err === "function") {
            const err = BigInt(ex.__take_err());
            if (err !== 0n) throw new Error("entry execution failed: " + errorText(err));
        }

        // The host owns HTTP: per request, write the event string into guest linear memory,
        // call the wasm-exported dispatch(ptr, len), then turn the returned JSON into qzjs's response shape. AOT and wasm share the same path.
        const serveFn = typeof serve === "function" ? serve : null;
        /* Request-boundary snapshot: dispatch is request-scoped; the arena and handle table roll back after each request.
         * Guest state that survives across requests must be allocated before the snapshot (module initialization) or live in host handles. */
        const handleMark = typeof ex.save_handles === "function" ? ex.save_handles() : null;
        const arenaMark = typeof ex.__bump_mark === "function" ? ex.__bump_mark() : null;
        if (serveFn && typeof ex.dispatch === "function") {
            const port = Number((globalThis.env && globalThis.env.PORT) || 18080);
            serveFn({ port: port }, (req) => {
                /* Always roll back at request end (success, throw, or failed response JSON parse alike): if the error path
                 * did not roll back, the handle table and bump arena would grow net per request until heap exhaustion. */
                let ptr = 0, out = null;
                try {
                    const event = utf8.encode(JSON.stringify({
                        method: req.method, pathname: req.pathname, search: req.search,
                        headers: req.headers || {},
                    }));
                    ptr = ex.malloc ? ex.malloc(event.length + 1) : alloc(event.length + 1);
                    new Uint8Array(memory.buffer, ptr, event.length).set(event);
                    out = ex.dispatch(fromJSNumber(ptr), fromJSNumber(event.length));
                    if (typeof ex.__take_err === "function") {
                        const err = BigInt(ex.__take_err());
                        if (err !== 0n) throw new Error("dispatch: " + errorText(err));
                    }
                    const raw = readGuestString(out);
                    let res;
                    try { res = JSON.parse(raw); }
                    catch (e) { res = { status: 200, headers: { "Content-Type": "text/plain" }, body: raw }; }
                    return { status: res.status || 200, headers: res.headers || {}, _body: res.body || "" };
                } catch (e) {
                    console.error("qzc dispatch error: " + e);
                    return { status: 500, headers: { "Content-Type": "text/plain" }, _body: "dispatch error: " + e };
                } finally {
                    // Free this request's temporary guest allocations, then roll the arena/handle table back to the snapshot
                    try {
                        if (out !== null) {
                            const u = BigInt.asUintN(64, BigInt(out));
                            if (ex.free && Number(u >> 48n) === 0x7FFA) ex.free(Number(u & 0xFFFFFFFFn));
                        }
                        if (ptr && ex.free) ex.free(ptr);
                        if (handleMark !== null) ex.restore_handles(handleMark);
                        if (arenaMark !== null) ex.__bump_unwind(arenaMark);
                    } catch (cleanupError) {
                        console.error("qzc dispatch cleanup error: " + cleanupError);
                    }
                }
            });
            console.log("serving on " + port);
        }

        // In serve mode the tick loop stays resident: HTTP requests can return to the guest at any time,
        // and destroying the runtime would set g_current_rt to NULL and silently degrade every qz.* primitive to 0. One-shot scripts still exit on the quiet count.
        const serving = !!(serveFn && typeof ex.dispatch === "function");
        let quiet = 0;
        while (serving || quiet < 4) {
            const work = ex.qz_tick(rt);
            quiet = work > 0 ? 0 : quiet + 1;
            await new Promise(resolve => setTimeout(resolve, 0));
        }
    } finally {
        ex.qz_destroy(rt);
    }
})().catch(error => {
    const message = error && error.message || String(error);
    console.error("qzc: " + message);
    if (error && error.stack) console.error(error.stack);
    throw error;
});`;
