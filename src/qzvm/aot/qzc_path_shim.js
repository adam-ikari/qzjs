"use strict";
const root = () => globalThis.__qzcCwd || "/";

function normalize(path) {
    const absolute = path.startsWith("/");
    const parts = [];
    for (const part of path.split("/")) {
        if (!part || part === ".") continue;
        if (part === "..") parts.pop();
        else parts.push(part);
    }
    return (absolute ? "/" : "") + parts.join("/") || (absolute ? "/" : ".");
}

function resolve(...paths) {
    let out = "";
    for (const path of paths) {
        if (!path) continue;
        if (path.startsWith("/")) out = path;
        else out = out ? out + "/" + path : root() + "/" + path;
    }
    return normalize(out);
}

function dirname(path) {
    const value = normalize(path);
    const at = value.lastIndexOf("/");
    return at <= 0 ? "/" : value.slice(0, at);
}

function basename(path, suffix) {
    let value = normalize(path);
    const at = value.lastIndexOf("/");
    value = at < 0 ? value : value.slice(at + 1);
    if (suffix && value.endsWith(suffix)) value = value.slice(0, -suffix.length);
    return value;
}

function extname(path) {
    const value = basename(path);
    const at = value.lastIndexOf(".");
    return at <= 0 ? "" : value.slice(at);
}

function join(...paths) { return normalize(paths.filter(Boolean).join("/")); }

function relative(from, to) {
    const a = resolve(from).split("/").filter(Boolean);
    const b = resolve(to).split("/").filter(Boolean);
    let i = 0;
    while (i < a.length && i < b.length && a[i] === b[i]) i++;
    return [...a.slice(i).map(() => ".."), ...b.slice(i)].join("/");
}

function parse(path) {
    const dir = dirname(path);
    const base = basename(path);
    const ext = extname(base);
    return { root: path.startsWith("/") ? "/" : "", dir, base, ext, name: ext ? base.slice(0, -ext.length) : base };
}

function format(value) {
    if (value.dir) return normalize(value.dir + "/" + (value.base || ""));
    return value.base || "";
}

const path = { resolve, normalize, dirname, basename, extname, join, relative, parse, format,
               isAbsolute: value => value.startsWith("/"), sep: "/", delimiter: ":" };
path.posix = path;
path.win32 = path;
module.exports = path;
