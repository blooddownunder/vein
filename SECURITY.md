# Security

Vein is a preview. Its encryption handshake has had no independent review. Use a trusted network and keep the UDP port closed to the internet. Discovery is optional; it announces a display on the LAN and gives no access by itself.

- Show invitations privately. Anyone who sees an unused QR code or link can claim that device's access for the next five minutes. Once paired, access lasts until revoked. Disconnect viewers first and close any terminal containing an unused code before others connect. Keep invitations, keys, private launch URLs and device files out of screenshots, shell histories and bug reports.
- Choose **View only** when input is unnecessary. Viewers can still see sensitive information and may hear sound. Control can include sign-in screens, administrative prompts and clipboard contents.
- Create a separate invitation for each person and device. If you lose a device, revoke it on the sharing computer. Deleting a saved computer on the client only removes its local copy. Revoking the original shared key affects everyone using it.
- Verify the name, address, port and intended access before accepting a link. On NanoKVM, change the default password and enable HTTPS before pairing. Open the browser viewer from its local app. The public download website never needs a pairing link or key.

Please report a weakness privately: on GitHub, **Security**, then **Report a vulnerability**. Do not open a public issue for it. Only the newest version gets fixes.
