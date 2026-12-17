/**
 * qzjs polyfill: the gRPC/HTTP2 stack, as one swappable wiring unit.
 *
 * `index.js` imports this through the virtual specifier `@qzjs/grpc-stack`,
 * which polyfill/build.js aliases here when QZ_WITH_GRPC=1 and to
 * grpc-stack-stub.js when it is 0. Aliasing (rather than a runtime `if`) is
 * what actually keeps http2/hpack/protobuf/grpc out of the default
 * bundle: esbuild does not delete `if (false)` bodies unless it minifies, so a
 * guarded call would still ship ~3.5k lines.
 *
 * Serialization policy: protobuf is the only codec, so a qzjs client talks to
 * any standard gRPC peer (grpc-go, grpc-js, grpcurl, Envoy). Flatbuffers was
 * retired from the JS layer (see grpc.js header / ROADMAP H5).
 */

import { pal } from './pal.js';
import { lazyUnit } from './lazy.js';
import { setupHttp2 } from './http2.js';
import { setupHttp2Server } from './http2-server.js';
import { setupProtobuf } from './protobuf.js';
import { setupGrpc } from './grpc.js';
import { setupGrpcServer } from './grpc-server.js';

/**
 * G unit (lazy registration, design §3.4): changes setupGrpcStack's job from
 * "execute" to "register a lazy group". The three mount points grpc / protobuf /
 * qzjs.http2 share one setup -- first access to any of them triggers the 5
 * sub-setups (keeping the existing order).
 *
 * With QZ_WITH_GRPC=OFF, index.js imports grpc-stack-stub.js (empty function),
 * so this module never enters the bundle, no getter is registered, and
 * grpc.xxx is a plain ReferenceError, as before (the zero-byte OFF promise holds).
 */
export function setupGrpcStack() {
  lazyUnit(
    ['grpc', 'protobuf'],
    [[globalThis.qzjs, 'http2']],
    function () {
      setupHttp2(pal);
      setupHttp2Server(pal);
      setupProtobuf(pal);
      setupGrpc(pal);
      setupGrpcServer(pal);
    });
}

