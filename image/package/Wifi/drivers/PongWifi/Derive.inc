/* UniXNU shared nw_crypto.c, with temporary buffers cleared. */
void nw_pbkdf2_sha1(const char *pass, size_t plen, const uint8_t *salt, size_t slen, unsigned iterations, uint8_t *out, size_t olen) {
  for (uint32_t block = 1; olen; block++) {
    uint8_t msg[64 + 4], u[20], t[20]; size_t n = slen > 64 ? 64 : slen;   /* the salt of WPA2 is an SSID: at most 32 bytes */
    for (size_t i = 0; i < n; i++) msg[i] = salt[i];
    msg[n] = block >> 24; msg[n + 1] = block >> 16; msg[n + 2] = block >> 8; msg[n + 3] = block;
    nw_hmac_sha1((const uint8_t *)pass, plen, msg, n + 4, u);
    for (int i = 0; i < 20; i++) t[i] = u[i];
    for (unsigned it = 1; it < iterations; it++) { nw_hmac_sha1((const uint8_t *)pass, plen, u, 20, u); for (int i = 0; i < 20; i++) t[i] ^= u[i]; }
    size_t c = olen > 20 ? 20 : olen; for (size_t i = 0; i < c; i++) *out++ = t[i]; olen -= c; wifi_clear(u,sizeof u); wifi_clear(t,sizeof t); wifi_clear(msg,sizeof msg); } }

/* PRF-n: HMAC-SHA1(key, label || 0x00 || data || counter), counter from 0 */
void nw_prf(const uint8_t *key, size_t klen, const char *label, const uint8_t *data, size_t dlen, uint8_t *out, size_t bits) {
  uint8_t msg[128]; size_t ll = 0, n = 0, need = bits / 8;
  while (label[ll]) { msg[ll] = (uint8_t)label[ll]; ll++; }
  msg[ll++] = 0; for (size_t i = 0; i < dlen && ll + i < 127; i++) msg[ll + i] = data[i];
  n = ll + dlen;   /* dlen is bounded by the caller: 76 bytes for the key derivation */
  for (uint8_t c = 0; need; c++) { uint8_t h[20]; msg[n] = c; nw_hmac_sha1(key, klen, msg, n + 1, h);
    size_t k = need > 20 ? 20 : need; for (size_t i = 0; i < k; i++) *out++ = h[i]; need -= k; wifi_clear(h,sizeof h); } }
