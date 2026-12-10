# Security

Heart Link devices hold Wi-Fi passwords, a per-device server login and their group's signing key, and the server
holds a certificate authority, so security problems matter even for a hobby project.

## Reporting a problem

Please **don't open a public issue** for a security problem. Use GitHub's private reporting instead:
**Security** tab → **Report a vulnerability** on this repository. Include what you found, how to reproduce it, and
which part it affects (device firmware, admin panel, server scripts). You'll get a reply as soon as the maintainer
can; this is a spare-time project, so please allow a couple of weeks before going public.

## What's in scope

- The device sketch (`heart_link_amoled/`): message signing, invite-code enrolment, the Wi-Fi setup page, firmware
  updates.
- The admin panel and server scripts (`heart_link_server/`): Mosquitto set-up, dynamic-security permissions, the
  local web server.

The threat model (what the design does and doesn't protect against) is in
[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md). Bugs in Mosquitto, the ESP32 core or other libraries should go to
those projects.

## Keeping your own set-up safe

Never commit or share these; they're specific to your server:

| File | Made by | Holds |
|---|---|---|
| `heart_link_amoled/heartlink_server.h` | `setup-server.ps1` | Your server's address, certificate and the invite login |
| `C:\ProgramData\HeartLink\` (whole folder) | `setup-server.ps1`, `admin-panel.ps1` | Your certificate authority's private key, server key, admin password, viewer password |
| `dynamic-security.json` | Mosquitto | Every device's login and unused invite codes |
| Your DuckDNS token | duckdns.org | Lets anyone point your name somewhere else |

`.gitignore` already leaves out `heartlink_server.h`, `secrets.h` and common key and certificate file names, but
check `git status` before every commit. If one of them ever gets pushed, treat it as public: change the password or
token, or make a new certificate authority with `setup-server.ps1 -NewCertificateAuthority` and add the devices
again. Deleting the file in a later commit doesn't remove it from git history.
