# fs — filesystem reads and writes

Demonstrates `qzjs.fs` (libuv backend): write files, read them back, check existence, list a directory, delete.

## Running

```bash
./build/qzjs examples/fs/fs.js
```

## Expected output

```
wrote 2 files
read a.txt: "hello qzjs fs\n"
a.txt exists: true
missing exists: false
our files: qzfs_a.txt, qzfs_b.log
after deleting b.log (tmp qzfs leftovers): qzfs_a.txt
```

## Key points

- The API is `qzjs.fs.readFile` / `writeFile` / `exists` / `readdir` / `unlink`
  — **not** Node's `fs` module, and there is no `require('fs')`.
- All Promise style, so they can be `await`ed.
- The example writes files to `/tmp/qzfs_*` and cleans up after itself; after
  `readdir('/tmp')` it filters by prefix to avoid printing system files.
- Reading a missing path rejects; the example swallows the first cleanup with `try/catch`.
- For large binary files use `fsReadBinary` (zero-copy direct write to an ArrayBuffer), see
  [JS API: fs](/js-api/fs).

## Related docs

- [JS API: fs](/js-api/fs) — full signatures and error semantics
