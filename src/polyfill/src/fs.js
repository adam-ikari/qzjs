/**
 * qzjs Polyfill - File System Extension API
 *
 * 面向 WHATWG/W3C File System 标准（FileSystemHandle / DirectoryHandle /
 * FileHandle / File / Blob），不是 node:fs 的形状。node:fs 属于兼容层。
 *
 * PAL 提供的原语：fsRead/fsReadBinary/fsWrite/fsMkdir/fsExists/fsList/fsRemove。
 * PAL 的 fsExists 返回 "true"/"false" 字符串，fsList 返回 JSON 数组字符串。
 *
 * 内部实现面仍挂在 globalThis.qzjs.fs（loader 等内部消费者用）。
 */

function joinPath(dir, name) {
  if (dir === '/') return '/' + name;
  return dir.replace(/\/$/, '') + '/' + name;
}

function domError(name, message) {
  var err = new Error(message);
  err.name = name;
  return err;
}

/* PAL 拒绝的是裸字符串：在边界统一包成有 name 的 DOMException 风格错误。
 * 名字按原文归类，归不出来就 UnknownError（保留原文，不丢信息）。 */
async function palCall(fn, args) {
  try {
    return await fn.apply(null, args);
  } catch (e) {
    if (e && typeof e === 'object' && e.name) throw e;
    var msg = String(e);
    var name = /not found|no such file/i.test(msg) ? 'NotFoundError'
      : /permission|denied|not allowed/i.test(msg) ? 'NotAllowedError'
      : /exists/i.test(msg) ? 'TypeMismatchError'
      : 'UnknownError';
    throw domError(name, msg);
  }
}

async function statEntry(pal, path) {
  if (typeof pal.fsStat !== 'function') return null;   // 旧宿主：未知类型
  try { return JSON.parse(await palCall(pal.fsStat, [path])); }
  catch (e) { if (e.name === 'NotFoundError') return null; throw e; }
}

class Blob {
  constructor(parts, options) {
    var chunks = parts || [];
    var size = 0;
    for (var i = 0; i < chunks.length; i++) size += chunks[i] ? chunks[i].length : 0;
    var bytes = new Uint8Array(size);
    var at = 0;
    for (var j = 0; j < chunks.length; j++) {
      if (!chunks[j]) continue;
      bytes.set(chunks[j], at);
      at += chunks[j].length;
    }
    this._bytes = bytes;
    this.type = (options && options.type) || '';
    this.size = size;
  }
  async arrayBuffer() { return this._bytes.buffer.slice(this._bytes.byteOffset, this._bytes.byteOffset + this._bytes.byteLength); }
  async text() { return new TextDecoder().decode(this._bytes); }
  slice(start, end, type) {
    return new Blob([this._bytes.subarray(start || 0, end === undefined ? this._bytes.length : end)], { type: type || this.type });
  }
}

class File extends Blob {
  constructor(parts, name, options) {
    super(parts, options);
    this.name = String(name);
    this.lastModified = (options && options.lastModified) || Date.now();
  }
}

class FileSystemHandle {
  constructor(kind, name, path, pal, mode) {
    this.kind = kind;
    this.name = name;
    this._path = path;
    this._pal = pal;
    // 权限模式：'read' | 'readwrite'。默认 readwrite；调用方（getDirectory）
    // 可显式降为 read，之后所有写操作被 NotAllowedError 拒绝。
    this._mode = mode === 'read' ? 'read' : 'readwrite';
  }
  async isSameEntry(other) { return other instanceof FileSystemHandle && other._path === this._path; }
  // 无 UI 可弹：能给的权限直接 granted，给不了的返回 denied 而不是假装 granted。
  async queryPermission(options) {
    var want = (options && options.mode) || 'read';
    return want === 'read' || this._mode === 'readwrite' ? 'granted' : 'denied';
  }
  async requestPermission(options) { return this.queryPermission(options); }
  _requireWrite() {
    if (this._mode !== 'readwrite')
      throw domError('NotAllowedError', 'handle is read-only: ' + this._path);
  }
}

class FileSystemFileHandle extends FileSystemHandle {
  constructor(name, path, pal, mode) { super('file', name, path, pal, mode); }

  async getFile() {
    if ((await palCall(this._pal.fsExists, [this._path])) !== 'true')
      throw domError('NotFoundError', 'file not found: ' + this._path);
    var buf = await palCall(this._pal.fsReadBinary, [this._path]);
    return new File([new Uint8Array(buf)], this.name);
  }

  async createWritable() {
    this._requireWrite();
    var pal = this._pal, path = this._path;
    var chunks = [];
    var closed = false;
    return {
      write: async function (data) { chunks.push(typeof data === 'string' ? new TextEncoder().encode(data) : new Uint8Array(data)); },
      seek: async function () { throw domError('NotSupportedError', 'seek is not supported yet'); },
      truncate: async function () { throw domError('NotSupportedError', 'truncate is not supported yet'); },
      // 关时装一次写：有 fd 面就走 pwrite+ftruncate（字节精确，任意二进制）；
      // 旧宿主退回文本 fsWrite。
      close: async function () {
        if (closed) throw domError('InvalidStateError', 'writable is closed');
        closed = true;
        var bytes = concat(chunks);
        if (typeof pal.fsOpenSync === 'function') {
          var fd = pal.fsOpenSync(path);
          try {
            if (bytes.length)
              pal.fsPwriteSync(fd, bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength), 0);
            pal.fsFtruncateSync(fd, bytes.length);
            pal.fsFsyncSync(fd);
          } finally { pal.fsCloseSync(fd); }
        } else {
          await palCall(pal.fsWrite, [path, new TextDecoder().decode(bytes)]);
        }
      }
    };
  }

  // W3C FileSystemSyncAccessHandle：同步随机访问。底层是 fd（pread/pwrite/
  // ftruncate/fsync），不是路径级原语的模拟。
  async createSyncAccessHandle() {
    this._requireWrite();
    var pal = this._pal;
    if (typeof pal.fsOpenSync !== 'function')
      throw domError('NotSupportedError', 'host has no fd-level access: ' + this._path);
    var fd = pal.fsOpenSync(this._path);
    var closed = false;
    function check() { if (closed) throw domError('InvalidStateError', 'access handle is closed'); }
    function viewOf(buffer) {
      return buffer instanceof ArrayBuffer ? new Uint8Array(buffer)
        : new Uint8Array(buffer.buffer, buffer.byteOffset, buffer.byteLength);
    }
    return {
      read: function (buffer, options) {
        check();
        var view = viewOf(buffer);
        var bytes = new Uint8Array(pal.fsPreadSync(fd, (options && options.at) || 0, view.byteLength));
        view.set(bytes);
        return bytes.length;
      },
      write: function (buffer, options) {
        check();
        var view = viewOf(buffer);
        return pal.fsPwriteSync(fd, view.slice().buffer, (options && options.at) || 0);
      },
      truncate: function (size) { check(); pal.fsFtruncateSync(fd, size); },
      getSize: function () { check(); return pal.fsSizeSync(fd); },
      flush: function () { check(); pal.fsFsyncSync(fd); },
      close: function () { check(); pal.fsCloseSync(fd); closed = true; }
    };
  }
}

function concat(chunks) {
  var size = 0, i;
  for (i = 0; i < chunks.length; i++) size += chunks[i].length;
  var out = new Uint8Array(size), at = 0;
  for (i = 0; i < chunks.length; i++) { out.set(chunks[i], at); at += chunks[i].length; }
  return out;
}

class FileSystemDirectoryHandle extends FileSystemHandle {
  constructor(name, path, pal, mode) { super('directory', name, path, pal, mode); }

  async getFileHandle(name, options) {
    var creating = !!(options && options.create);
    if (creating) this._requireWrite();
    var path = joinPath(this._path, name);
    var info = await statEntry(this._pal, path);
    if (info && info.type === 'directory')
      throw domError('TypeMismatchError', 'path is a directory: ' + path);
    if (!info) {
      if (!creating) throw domError('NotFoundError', 'file not found: ' + path);
      await palCall(this._pal.fsWrite, [path, '']);
    }
    return new FileSystemFileHandle(name, path, this._pal, this._mode);
  }

  async getDirectoryHandle(name, options) {
    var creating = !!(options && options.create);
    if (creating) this._requireWrite();
    var path = joinPath(this._path, name);
    var info = await statEntry(this._pal, path);
    if (info && info.type !== 'directory')
      throw domError('TypeMismatchError', 'path is not a directory: ' + path);
    if (!info) {
      if (!creating) throw domError('NotFoundError', 'directory not found: ' + path);
      if (typeof this._pal.fsMkdir !== 'function')
        throw domError('NotSupportedError', 'host has no mkdir capability: ' + path);
      await palCall(this._pal.fsMkdir, [path]);
    }
    return new FileSystemDirectoryHandle(name, path, this._pal, this._mode);
  }

  async removeEntry(name, options) {
    this._requireWrite();
    var path = joinPath(this._path, name);
    var info = await statEntry(this._pal, path);
    if (!info) throw domError('NotFoundError', 'entry not found: ' + path);
    if (info.type === 'directory') {
      var names = JSON.parse(await palCall(this._pal.fsList, [path]))
        .filter(function (n) { return n !== '.' && n !== '..'; });
      if (names.length && !(options && options.recursive))
        throw domError('InvalidModificationError', 'directory not empty: ' + path);
      var child = new FileSystemDirectoryHandle(name, path, this._pal, this._mode);
      for (var i = 0; i < names.length; i++) await child.removeEntry(names[i], { recursive: true });
      await palCall(this._pal.fsRmdir, [path]);
    } else {
      await palCall(this._pal.fsRemove, [path]);
    }
  }

  async *values() {
    var names = JSON.parse(await palCall(this._pal.fsList, [this._path]));
    for (var i = 0; i < names.length; i++) {
      var name = names[i];
      if (name === '.' || name === '..') continue;
      var path = joinPath(this._path, name);
      var info = await statEntry(this._pal, path);
      if (info && info.type === 'directory')
        yield new FileSystemDirectoryHandle(name, path, this._pal, this._mode);
      else
        yield new FileSystemFileHandle(name, path, this._pal, this._mode);
    }
  }
  async *keys() { for await (var h of this.values()) yield h.name; }
  async *entries() { for await (var h of this.values()) yield [h.name, h]; }

  // 返回从本目录到 possibleDescendant 的路径分量；不在子树内返回 null。
  async resolve(possibleDescendant) {
    if (!(possibleDescendant instanceof FileSystemHandle)) return null;
    if (possibleDescendant._path === this._path) return [];
    var prefix = this._path === '/' ? '/' : this._path.replace(/\/$/, '') + '/';
    var target = possibleDescendant._path;
    if (target.indexOf(prefix) !== 0) return null;
    return target.slice(prefix.length).split('/').filter(Boolean);
  }
}

export function setupFS(pal) {
  if (!globalThis.qzjs) globalThis.qzjs = {};

  var fs = {
    // ── W3C File System 面 ────────────────────────────────────────────
    File,
    Blob,
    FileSystemHandle,
    FileSystemFileHandle,
    FileSystemDirectoryHandle,
    // OPFS 的根是每个来源的沙箱目录。qzjs 没有 Node 的 process/cwd 全局，
    // 根目录由调用方给定（默认 "/"；"/" 通常不可写，测试/应用应传可写目录）。
    // options.mode = "read" 得到只读句柄（写操作抛 NotAllowedError）；
    // 默认 "readwrite"。
    getDirectory: async function (root, options) {
      var p = root || '/';
      var name = p === '/' ? '/' : p.replace(/\/$/, '').split('/').pop();
      return new FileSystemDirectoryHandle(name, p, pal, options && options.mode);
    },

    // ── 内部实现面（loader 等使用；不是 Node API）────────────────────
    async readFile(path, options) {
      return await palCall(pal.fsRead, [path]);
    },
    async readFileBinary(path) {
      return await palCall(pal.fsReadBinary, [path]);
    },
    async writeFile(path, data) {
      await palCall(pal.fsWrite, [path, typeof data === 'string' ? data : String(data)]);
    },
    async exists(path) {
      return (await palCall(pal.fsExists, [path])) === 'true';
    },
    async readdir(path) {
      return JSON.parse(await palCall(pal.fsList, [path]));
    },
    async stat(path) {
      return JSON.parse(await palCall(pal.fsStat, [path]));
    },
    async unlink(path) {
      await palCall(pal.fsRemove, [path]);
    },
    async rmdir(path) {
      await palCall(pal.fsRmdir, [path]);
    },

    // ── 同步面（Node 兼容层的底座；PAL 的 POSIX 同步原语）──────────────
    readFileSync(path) { return pal.fsReadSync(path); },
    readFileBinarySync(path) {
      var fd = pal.fsOpenSync(path, "r");
      try { return pal.fsPreadSync(fd, 0, pal.fsSizeSync(fd)); }
      finally { pal.fsCloseSync(fd); }
    },
    writeFileSync(path, data) {
      pal.fsWriteSync(path, typeof data === 'string' ? data : String(data));
    },
    existsSync(path) { return pal.fsExistsSync(path); },
    statSync(path) { return pal.fsStatSync(path, true); },
    lstatSync(path) { return pal.fsStatSync(path, false); },
    mkdirSync(path, options) { pal.fsMkdirSync(path, !!(options && options.recursive)); },
    readdirSync(path) { return pal.fsReaddirSync(path); },
    unlinkSync(path) { pal.fsRemoveSync(path); },
    rmdirSync(path) { pal.fsRmdirSync(path); },
    renameSync(from, to) { pal.fsRenameSync(from, to); },
    realpathSync(path) { return pal.fsRealpathSync(path); },
    chmodSync(path, mode) { pal.fsChmodSync(path, mode); },
    accessSync(path, mode) { pal.fsAccessSync(path, mode); },
    openSync(path, flags, mode) {
      return mode === undefined ? pal.fsOpenSync(path, flags) : pal.fsOpenSync(path, flags, mode);
    },
    closeSync(fd) { pal.fsCloseSync(fd); },
    readSync(fd, len) { return pal.fsReadFdSync(fd, len); },
    writeSync(fd, data) {
      var ab = data instanceof ArrayBuffer ? data : new Uint8Array(data).buffer;
      return pal.fsWriteFdSync(fd, ab);
    },
    preadSync(fd, offset, len) { return pal.fsPreadSync(fd, offset, len); },
    pwriteSync(fd, data, offset) { return pal.fsPwriteSync(fd, data, offset); },
    fstatSync(fd) { return pal.fsFstatSync(fd); },
    ftruncateSync(fd, size) { pal.fsFtruncateSync(fd, size); },
    fsyncSync(fd) { pal.fsFsyncSync(fd); },
    sizeSync(fd) { return pal.fsSizeSync(fd); },
  };

  if (!globalThis.Blob) globalThis.Blob = Blob;
  if (!globalThis.File) globalThis.File = File;
  if (!globalThis.navigator) globalThis.navigator = {};
  if (!globalThis.navigator.storage) globalThis.navigator.storage = {};
  if (!globalThis.navigator.storage.getDirectory) {
    globalThis.navigator.storage.getDirectory = fs.getDirectory;   // 同一实现（可选 root 透传）
  }
  globalThis.qzjs.fs = fs;
}
