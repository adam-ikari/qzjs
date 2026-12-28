# broadcast — BroadcastChannel cross-context messaging

Demonstrates `BroadcastChannel`: broadcasting between instances of the same-named channel, with the **sending instance not receiving its own message**.
In real scenarios these instances can come from isolated workers or contexts.

## Running

```bash
./build/qzjs examples/broadcast/broadcast.js
```

## Expected output

```
consumer received: {"kind":"job","id":1,"payload":"do-something"}
consumer received: {"kind":"job","id":2,"payload":"do-other"}
consumer received: {"kind":"shutdown"}
consumer closed
done
```

## Key points

- One "consumer" instance attaches `onmessage`, two "producer" instances call `postMessage` —
  the consumer receives two jobs, while the producers do not receive their own messages, so only two job lines appear.
- After `channel.close()` no more messages are received; the example closes on `shutdown`.
- Messages go through structured cloning, passed by value.
- It is also used for cross-instance (including worker) communication; within the same process it is shared-memory transfer with no serialization cost.

## Related docs

- [JS API: BroadcastChannel](/js-api/broadcast-channel)
- [JS API: MessageChannel](/js-api/message-channel) — point-to-point channel
