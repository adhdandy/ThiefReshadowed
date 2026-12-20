// The Google client that cloud saves sign in as. The build puts it in the
// manifest as launcher/google_client.py encrypted it: base64url(nonce,
// ciphertext, tag), with HMAC-SHA256 as the keystream and for the tag. That
// hides it from a look at the app, no more: the key is right here.
package org.thiefreshadowed;

import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.security.GeneralSecurityException;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.Base64;
import javax.crypto.Mac;
import javax.crypto.spec.SecretKeySpec;

final class GoogleClient {
  private static final String KEY = "org.thiefreshadowed: the Google client of cloud saves";

  final String id, secret;

  GoogleClient(String encrypted) throws GeneralSecurityException {
    final byte[] all;
    try {
      all = Base64.getUrlDecoder().decode(encrypted);
    } catch (IllegalArgumentException e) {
      throw new GeneralSecurityException("not a client", e);
    }
    if (all.length < 32) throw new GeneralSecurityException("no client");
    final byte[] body = Arrays.copyOf(all, all.length - 16), nonce = Arrays.copyOf(all, 16);
    final byte[] tag = Arrays.copyOfRange(all, body.length, all.length);
    if (!MessageDigest.isEqual(tag, Arrays.copyOf(mac("tag", body, -1), 16)))
      throw new GeneralSecurityException("the client is damaged");
    final byte[] text = Arrays.copyOfRange(body, 16, body.length);
    byte[] stream = null;
    for (int i = 0; i < text.length; ++i) {
      if (i % 32 == 0) stream = mac("stream", nonce, i / 32);
      text[i] ^= stream[i % 32];
    }
    final String[] parts = new String(text, StandardCharsets.UTF_8).split("\n", 2);
    if (parts.length != 2) throw new GeneralSecurityException("not a client");
    id = parts[0];
    secret = parts[1];
  }

  // With `block` (not -1) as a last byte.
  private static byte[] mac(String use, byte[] data, int block) throws GeneralSecurityException {
    final ByteArrayOutputStream text = new ByteArrayOutputStream();
    final byte[] name = use.getBytes(StandardCharsets.UTF_8);
    text.write(name, 0, name.length);
    text.write(data, 0, data.length);
    if (block >= 0) text.write(block);
    final Mac mac = Mac.getInstance("HmacSHA256");
    mac.init(new SecretKeySpec(KEY.getBytes(StandardCharsets.UTF_8), "HmacSHA256"));
    return mac.doFinal(text.toByteArray());
  }
}
