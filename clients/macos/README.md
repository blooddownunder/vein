# Vein for the Mac (client)

`apple/deploy-mac.sh KEYFILE` builds and signs the app, puts it in Applications and saves the key for the computer that `apple/local.env` names. It shares the iPhone app's code: hardware video, sound, both live panels, and two-way clipboard.

To pair another VM, click **Add connection**, enter its host and UDP port, then use **Paste Key** for a copied 64-digit hex key or **Choose File…** for a key file. Click **Save** to store the key in the Mac's Keychain.

- Command is Super, Option is Alt, right Option is AltGr. On Omarchy, Command + C and Command + V copy and paste between the Mac and the guest.
- To send Command + Space and Command + Tab to the guest, turn on "Send Mac Shortcuts to the VM" and allow Vein under Accessibility.
- Control + Option + F is full screen, Control + Option + Q disconnects.
- The clipboard is shared only while the window is in front. What password managers mark as secret is sent only when you paste it.
