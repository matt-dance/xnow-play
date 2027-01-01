# Security

XNOW Play handles your NVIDIA login, so please report security problems privately: open the repository's **Security** tab and
choose **Report a vulnerability**. Do not open a public issue, and do not include real tokens or account files.

Only the latest build is supported.

What the app does with your data:

- You sign in on NVIDIA's website. XNOW Play never sees your password. It stores the tokens NVIDIA issues in `account.bin`,
  encrypted with DPAPI on Xbox. The desktop test tool stores them in a plain file that only your user can read.
- It connects to NVIDIA only. There is no telemetry and no server run by this project.
- **Network KBM** is off by default. When enabled, it listens on your local network (UDP port 47999) and requires an
  ephemeral 4-digit PIN with ChaCha20-Poly1305 authenticated encryption; the PIN rotates automatically after repeated
  failed attempts.
- Logs leave out tokens, session IDs and addresses. If you find one that does not, that is a security problem.
