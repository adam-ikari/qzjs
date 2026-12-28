/* qzjs example: broadcast — BroadcastChannel cross-context messaging
 *
 * Demonstrates BroadcastChannel: broadcast between different instances of the
 * same-named channel (the sending instance does not receive its own message).
 * In real scenarios, instances can come from isolated workers / contexts.
 *
 * Run:
 *   ./build/qzjs examples/broadcast/broadcast.js
 */
const channel = new BroadcastChannel('jobs');

// One "consumer" instance: receives messages
channel.onmessage = (e) => {
  console.log('consumer received:', JSON.stringify(e.data));
  if (e.data.kind === 'shutdown') {
    console.log('consumer closed');
    channel.close();
  }
};

// Two "producer" instances: send messages (not delivered to themselves)
const p1 = new BroadcastChannel('jobs');
const p2 = new BroadcastChannel('jobs');

p1.postMessage({ kind: 'job', id: 1, payload: 'do-something' });
p2.postMessage({ kind: 'job', id: 2, payload: 'do-other' });
p1.postMessage({ kind: 'shutdown' });

// Wind down (lets the message events dispatch)
setTimeout(() => {
  p1.close();
  p2.close();
  console.log('done');
}, 50);
