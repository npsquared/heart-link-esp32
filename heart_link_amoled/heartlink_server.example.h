// Template for heartlink_server.h: your server's address, certificate and the
// login devices use to collect invite codes.
//
// On Windows you don't need this: heart_link_server/setup-server.ps1 writes
// heartlink_server.h for you. Otherwise, copy this file to heartlink_server.h
// in this folder and fill it in. git ignores heartlink_server.h: never commit
// or share it.
//
// Without heartlink_server.h the sketch still builds, but devices can only be
// set up over USB (admin panel, or "HL CONFIG" for a hosted broker).
#pragma once
#define HL_SERVER_HOST "yourname.duckdns.org"   // your server's internet name
#define HL_SERVER_PORT 8883
#define HL_ENROLL_USER "heartlink-enroll"
#define HL_ENROLL_PASS "the-enroll-password-from-server.json"
// Your certificate authority's certificate (ca.crt), not its private key
const char HL_SERVER_CA[] = R"HLCA(-----BEGIN CERTIFICATE-----
paste the contents of ca.crt here
-----END CERTIFICATE-----
)HLCA";
