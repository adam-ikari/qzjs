/* qzjs example: fs — filesystem reads and writes
 *
 * Demonstrates qzjs.fs (libuv backend): write files, read back, check
 * existence, list a directory, delete.
 * Note the API names are readFile / writeFile / exists / readdir / unlink.
 *
 * Run:
 *   ./build/qzjs examples/fs/fs.js
 */
(async () => {
  var base = '/tmp/qzfs_';

  // Prepare the directory
  try { await qzjs.fs.unlink(base + 'a.txt'); } catch (e) {}
  try { await qzjs.fs.unlink(base + 'b.log'); } catch (e) {}

  // 1) Write files
  await qzjs.fs.writeFile(base + 'a.txt', 'hello qzjs fs\n');
  await qzjs.fs.writeFile(base + 'b.log', 'log line\nsecond line\n');
  console.log('wrote 2 files');

  // 2) Read back
  console.log('read a.txt:', JSON.stringify(await qzjs.fs.readFile(base + 'a.txt')));

  // 3) exists
  console.log('a.txt exists:', await qzjs.fs.exists(base + 'a.txt'));
  console.log('missing exists:', await qzjs.fs.exists(base + 'nope.txt'));

  // 4) readdir to list the directory
  var entries = await qzjs.fs.readdir('/tmp');
  const ours = entries.filter(n => n.startsWith('qzfs_'));
  console.log('our files:', ours.join(', '));

  // 5) Delete + verify
  await qzjs.fs.unlink(base + 'b.log');
  const left = (await qzjs.fs.readdir('/tmp')).filter(n => n.startsWith('qzfs_'));
  console.log('after deleting b.log (tmp qzfs leftovers):', left.join(', '));

  // 6) Final cleanup, leaving no trace
  await qzjs.fs.unlink(base + 'a.txt');
})();
