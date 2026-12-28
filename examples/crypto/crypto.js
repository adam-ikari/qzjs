/*
 * qzjs — crypto: WebCrypto crypto.subtle encryption + digest
 *
 * Demonstrates the WinterTC-compatible crypto.subtle (mbedTLS backend):
 *   - SHA-256 digest
 *   - AES-GCM symmetric encryption (random key + IV)
 *
 * Run:
 *   ./build/qzjs examples/crypto/crypto.js
 */
(async () => {
const enc = new TextEncoder();

// 1) SHA-256 digest
const digest = await crypto.subtle.digest('SHA-256', enc.encode('hello qzjs'));
console.log('SHA-256(hello qzjs) =', [...new Uint8Array(digest)]
  .map(b => b.toString(16).padStart(2, '0')).join('').slice(0, 32) + '…');

// 2) AES-GCM symmetric encryption
const key = await crypto.subtle.generateKey(
  { name: 'AES-GCM', length: 256 }, true, ['encrypt', 'decrypt']);
const iv = crypto.getRandomValues(new Uint8Array(12));
const plaintext = enc.encode('secret message from qzjs');

const cipher = await crypto.subtle.encrypt(
  { name: 'AES-GCM', iv }, key, plaintext);
console.log('AES-GCM ciphertext length:', cipher.byteLength, 'bytes');

const decrypted = await crypto.subtle.decrypt(
  { name: 'AES-GCM', iv }, key, cipher);
console.log('decrypted text:', new TextDecoder().decode(decrypted));

// 3) Export/import the key (serializable to the host)
const exported = await crypto.subtle.exportKey('raw', key);
console.log('key export length:', exported.byteLength, 'bytes');
})();
