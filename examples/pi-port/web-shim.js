/**
 * Small web-platform globals pi expects but the qzc AOT guest does not provide:
 * AbortController/AbortSignal (pi-agent-core lifecycle) and structuredClone
 * (pi-ai message validation/faux provider). No-op on qzjs, whose polyfill
 * already defines them. structuredClone covers the structured-clone types pi
 * passes around (plain objects/arrays, Date, RegExp, ArrayBuffer, views,
 * Map, Set, Error) and throws DataCloneError for functions and symbols.
 */
(function () {
    const g = globalThis;

    function abortError() {
        const error = new Error("This operation was aborted");
        error.name = "AbortError";
        return error;
    }

    if (typeof g.AbortController === "undefined" || typeof g.AbortSignal === "undefined") {
        class AbortSignal {
            constructor() {
                this.aborted = false;
                this.reason = undefined;
                this.onabort = null;
                this._listeners = [];
            }
            addEventListener(type, listener, options) {
                if (type !== "abort" || typeof listener !== "function") return;
                if (this.aborted) return;
                this._listeners.push({ listener: listener, once: !!(options && options.once) });
            }
            removeEventListener(type, listener) {
                if (type !== "abort") return;
                this._listeners = this._listeners.filter((entry) => entry.listener !== listener);
            }
            throwIfAborted() {
                if (this.aborted) throw this.reason;
            }
            _abort(reason) {
                if (this.aborted) return;
                this.aborted = true;
                this.reason = reason === undefined ? abortError() : reason;
                const event = { type: "abort", target: this };
                if (typeof this.onabort === "function") this.onabort.call(this, event);
                const listeners = this._listeners;
                this._listeners = [];
                for (const entry of listeners) entry.listener.call(this, event);
            }
            static abort(reason) {
                const signal = new AbortSignal();
                signal._abort(reason);
                return signal;
            }
            static timeout(ms) {
                const signal = new AbortSignal();
                g.setTimeout(function () { signal._abort(abortError()); }, ms);
                return signal;
            }
            static any(signals) {
                const result = new AbortSignal();
                for (const source of signals) {
                    if (source.aborted) {
                        result._abort(source.reason);
                        break;
                    }
                    source.addEventListener("abort", function () { result._abort(source.reason); }, { once: true });
                }
                return result;
            }
        }
        class AbortController {
            constructor() {
                this.signal = new AbortSignal();
            }
            abort(reason) {
                this.signal._abort(reason);
            }
        }
        g.AbortSignal = AbortSignal;
        g.AbortController = AbortController;
    }

    if (typeof g.structuredClone !== "function") {
        function cloneValue(value, seen) {
            if (value === null || typeof value !== "object") {
                if (typeof value === "function" || typeof value === "symbol") {
                    const error = new Error("structuredClone: value could not be cloned");
                    error.name = "DataCloneError";
                    throw error;
                }
                return value;
            }
            if (seen.has(value)) return seen.get(value);
            if (value instanceof Date) return new Date(value.getTime());
            if (value instanceof RegExp) {
                const copy = new RegExp(value.source, value.flags);
                copy.lastIndex = value.lastIndex;
                return copy;
            }
            if (typeof ArrayBuffer !== "undefined" && value instanceof ArrayBuffer) return value.slice(0);
            if (typeof ArrayBuffer !== "undefined" && ArrayBuffer.isView(value)) {
                const buffer = value.buffer.slice(value.byteOffset, value.byteOffset + value.byteLength);
                if (typeof DataView !== "undefined" && value instanceof DataView) return new DataView(buffer);
                return new value.constructor(buffer);
            }
            if (Array.isArray(value)) {
                const copy = [];
                seen.set(value, copy);
                for (let i = 0; i < value.length; i++) copy[i] = cloneValue(value[i], seen);
                return copy;
            }
            if (value instanceof Map) {
                const copy = new Map();
                seen.set(value, copy);
                value.forEach((entryValue, key) => copy.set(cloneValue(key, seen), cloneValue(entryValue, seen)));
                return copy;
            }
            if (value instanceof Set) {
                const copy = new Set();
                seen.set(value, copy);
                value.forEach((entryValue) => copy.add(cloneValue(entryValue, seen)));
                return copy;
            }
            if (value instanceof Error) {
                const copy = new Error(value.message);
                copy.name = value.name;
                copy.stack = value.stack;
                seen.set(value, copy);
                return copy;
            }
            const copy = {};
            seen.set(value, copy);
            for (const key of Object.keys(value)) copy[key] = cloneValue(value[key], seen);
            return copy;
        }
        g.structuredClone = function structuredClone(value) {
            return cloneValue(value, new Map());
        };
    }
})();
