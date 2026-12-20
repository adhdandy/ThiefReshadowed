#!/usr/bin/env python3
"""Encrypts the Google client that cloud saves sign in as, for the launcher.

The client (type "TVs and Limited Input devices", see the README's Cloud saves)
has an ID and a secret. This writes them, encrypted, to
launcher/google_client.enc. git ignores that file. The launcher is compiled
with it and hands it to the Android build as it is; only the app decrypts it
(src/android/java/org/thiefreshadowed/GoogleClient.java). A build from this tree
takes the file itself (cmake/AndroidApk.cmake).

This keeps the secret out of the sources, the logs and plain sight, and no
more: the app has to decrypt it, so whoever takes the app apart can too.

Examples:
  python launcher/google_client.py                     (asks for the ID and the secret)
  python launcher/google_client.py client_secret.json  (the file Google offers for download)
  python launcher/google_client.py --remove
"""

import argparse
import base64
import getpass
import hashlib
import hmac
import json
import os
import sys
from pathlib import Path

OUT = Path(__file__).resolve().parent / "google_client.enc"
KEY = b"org.thiefreshadowed: the Google client of cloud saves"  # GoogleClient.java has the same


def mac(text):
    return hmac.new(KEY, text, hashlib.sha256).digest()


def encrypt(client_id, secret):
    """base64url(nonce, ciphertext, tag): HMAC-SHA256 as the keystream and for the tag."""
    plain = f"{client_id}\n{secret}".encode()
    nonce = os.urandom(16)
    stream = b"".join(mac(b"stream" + nonce + bytes([i])) for i in range(len(plain) // 32 + 1))
    body = nonce + bytes(a ^ b for a, b in zip(plain, stream))
    return base64.urlsafe_b64encode(body + mac(b"tag" + body)[:16]).decode().rstrip("=")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                     epilog=__doc__.split("\n\n", 1)[1],
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("json", nargs="?", type=Path, help="the client's JSON file from Google")
    parser.add_argument("--remove", action="store_true", help="delete the file")
    parser.add_argument("--out", type=Path, default=OUT, help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.remove:
        args.out.unlink(missing_ok=True)
        print("Removed.")
        return
    if args.json:
        data = json.loads(args.json.read_text(encoding="utf-8"))
        client = data.get("installed") or data.get("web") or data
        client_id, secret = client.get("client_id", ""), client.get("client_secret", "")
    else:
        client_id = input("Client ID: ").strip()
        secret = getpass.getpass("Client secret (not shown as you paste): ").strip()
    if not client_id.endswith(".apps.googleusercontent.com"):
        sys.exit("That is not a client ID: it ends in .apps.googleusercontent.com")
    if not secret or not secret.isascii() or not secret.isprintable() or " " in secret:
        sys.exit("The client secret is missing or not valid.")
    args.out.write_text(encrypt(client_id, secret) + "\n", encoding="ascii")
    print(f"Wrote {args.out}. Build the launcher again (python launcher/package.py).")


if __name__ == "__main__":
    main()
