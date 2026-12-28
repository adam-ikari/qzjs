/* qzjs example: websocket — WebSocket echo server
 *
 * Demonstrates serve()'s ws routes: /echo upgrades to WebSocket, onmessage echoes.
 * The WebSocket protocol is implemented in the pure-JS application layer (qzjs only
 * provides listen + upgrade + frame send/receive).
 *
 * Run (starts the server):
 *   ./build/qzjs examples/websocket/websocket.js
 * In another terminal, connect with the node client:
 *   node -e 'const W=require("ws");const w=new W("ws://127.0.0.1:19000/echo");w.on("open",()=>w.send("hello"));w.on("message",d=>{console.log("echo:",d.toString());process.exit(0)})'
 */
const PORT = 19000;

serve({
  port: PORT,
  ws: {
    '/echo': (conn) => {
      conn.onopen = () => console.log('client connected /echo');
      conn.onmessage = (ev) => {
        // text frame data is a string; binary frames are Uint8Array
        const text = typeof ev.data === 'string' ? ev.data : 'binary(' + ev.data.byteLength + 'b)';
        console.log('  received:', text);
        conn.send('echo: ' + text);
      };
      conn.onclose = () => console.log('client disconnected');
      conn.onerror = (e) => console.log('ws error');
    },
  },
}, (req) => 'HTTP request hit a non-ws path');
console.log('WebSocket echo server @ ws://127.0.0.1:' + PORT + '/echo');
