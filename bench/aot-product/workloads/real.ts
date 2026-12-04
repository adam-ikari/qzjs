// Realistic qzc workloads: repeated work over wire-shaped data.
//
// These are deliberately not constant-foldable: the JSON payload is selected
// from an array at runtime, HPACK/protobuf input is a byte array, and policy
// inputs are read from dynamic arrays.  The file is valid JavaScript so the
// same source can run under node and qzjs as the interp baseline.

// 1) Dynamic JSON ingest (Azure IoT / MQTT bridge payloads, observed shape).
//    The payload varies per record; JSON.parse cannot be folded or hoisted.
function jsonIngest(iterations) {
  const payloads = [
    '{"id":101,"status":"ok","value":17,"sensor":{"temp":21.5,"hum":48}}',
    '{"id":102,"status":"degraded","value":-4,"sensor":{"temp":31.0,"hum":62}}',
    '{"id":103,"status":"ok","value":42,"sensor":{"temp":19.5,"hum":44}}',
    '{"id":104,"status":"ok","value":0,"sensor":{"temp":22.5,"hum":51}}'
  ];
  let checksum = 0;
  for (let i = 0; i < iterations; i++) {
    const rec = JSON.parse(payloads[i & 3]);
    if (rec.status === 'ok' && rec.value >= 0) {
      checksum = checksum + rec.id + rec.value + rec.sensor.temp + rec.sensor.hum;
    } else {
      checksum = checksum + rec.id;
    }
  }
  return checksum;
}

// 2) HPACK integer codec (RFC 7541 §5.1), same algorithm as
//    src/polyfill/src/hpack.js decodeInt.  The byte sequence is the real
//    prefix-5 continuation encoding from RFC 7541 Appendix C.1.
function hpackIntDecode(iterations) {
  const wire = [0x0a, 0x1f, 0x9a, 0x0a, 0x1f, 0x9a, 0x0a];
  let checksum = 0;
  for (let r = 0; r < iterations; r++) {
    let pos = 0;
    while (pos < wire.length) {
      const first = wire[pos++];
      let value = first & 0x1f;
      if (value === 0x1f) {
        let shift = 0;
        while (pos < wire.length) {
          const b = wire[pos++];
          value = value + (b & 0x7f) * Math.pow(2, shift);
          shift = shift + 7;
          if ((b & 0x80) === 0) break;
        }
      }
      checksum = checksum + value;
    }
  }
  return checksum;
}

// 3) Protobuf wire decode (grpc HelloReply-shaped telemetry payload), same
//    varint/length-delimited parsing as src/polyfill/src/protobuf.js.
function protobufDecode(iterations) {
  const wire = [
    0x08, 0x96, 0x01, 0x10, 0x2a, 0x18, 0x03, 0x22, 0x04,
    0x74, 0x65, 0x73, 0x74, 0x08, 0xac, 0x02, 0x10, 0x7f,
    0x18, 0x05, 0x22, 0x03, 0x61, 0x62, 0x63
  ];
  let total = 0;
  for (let r = 0; r < iterations; r++) {
    let pos = 0;
    let sum = 0;
    while (pos < wire.length) {
      const tag = wire[pos++];
      const field = tag >> 3;
      const wireType = tag & 7;
      if (wireType === 2) {
        let len = 0;
        let shift = 0;
        while (pos < wire.length) {
          const b = wire[pos++];
          len = len | ((b & 0x7f) << shift);
          shift = shift + 7;
          if ((b & 0x80) === 0) break;
        }
        pos = pos + len;
        sum = sum + len;
      } else {
        let value = 0;
        let shift = 0;
        while (pos < wire.length) {
          const b = wire[pos++];
          value = value | ((b & 0x7f) << shift);
          shift = shift + 7;
          if ((b & 0x80) === 0) break;
        }
        sum = sum + value;
      }
      if (field === 0) break;
    }
    total = total + sum;
  }
  return total;
}

// 4) Device policy evaluation over a heterogeneous policy batch.  The inputs
//    vary per iteration, so no branch is loop-invariant.
function policyBatch(iterations) {
  const retries = [0, 1, 2, 5, 9];
  const timeouts = [100, 900, 2000, 7000, 12000];
  const names = ['edge-a', 'gw', 'strict-mode', 'x', 'device-007'];
  let score = 0;
  for (let i = 0; i < iterations; i++) {
    const retry = retries[i % 5];
    const timeout = timeouts[i % 5];
    const name = names[i % 5];
    let s = 0;
    if (retry < 0) s = s + 1;
    if (timeout > 5000) s = s + 1;
    if (name.length < 3) s = s + 1;
    score = score + s + retry;
  }
  return score;
}

function runLoad(name, arg) {
  if (name === 'jsonIngest') return jsonIngest(arg);
  if (name === 'hpackIntDecode') return hpackIntDecode(arg);
  if (name === 'protobufDecode') return protobufDecode(arg);
  if (name === 'policyBatch') return policyBatch(arg);
  return -1;
}

export function main() {
  const loads = [
    ['jsonIngest', 1000],
    ['hpackIntDecode', 1000],
    ['protobufDecode', 1000],
    ['policyBatch', 1000]
  ];
  const out = [];
  for (let li = 0; li < loads.length; li++) {
    const name = loads[li][0];
    const arg = loads[li][1];
    const check = runLoad(name, arg);
    const unit = Date.now();
    const warm = runLoad(name, arg);
    const elapsed = Date.now() - unit;
    const reps = elapsed <= 0 ? 20 : Math.max(1, Math.min(20, Math.floor(50 / elapsed)));
    const ts = [];
    for (let r = 0; r < 5; r++) {
      const start = Date.now();
      for (let k = 0; k < reps; k++) runLoad(name, arg);
      ts.push((Date.now() - start) / reps);
    }
    ts.sort(function (a, b) { return a - b; });
    out.push({ load: name, N: arg, p50_ms: ts[2], p95_ms: ts[4], check: check, warm: warm });
  }
  console.log('RESULT ' + JSON.stringify(out));
}
