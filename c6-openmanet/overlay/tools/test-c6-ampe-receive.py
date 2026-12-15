#!/usr/bin/env python3
"""Compile the actual AMPE receiver with an authenticated-decrypt test double.

Checks receiver bounds and state updates, not the AES-SIV implementation itself.
No hardware, gateway access, credentials, or installed firmware are involved.
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = root / "components/halow/components/mm-iot-sdk/framework/morselib/src/umac/mesh/umac_mesh.c"
text = source.read_text()
start = text.index("static bool mesh_process_ampe(")
end = text.index("/* --- HWMP", start)
receiver = text[start:end]
prefix = r'''
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define AMPE_AES_BLOCK_SIZE 16
#define MESH_RSN_FRAME_MIC_OFFSET 6
#define WLAN_EID_AMPE 139
#define WLAN_EID_SUPP_RATES 1
#define WLAN_SP_MESH_PEERING_OPEN 1
#define MMLOG_WRN(...) ((void)0)
#define MM_MAC_ADDR_FMT "%02x:%02x:%02x:%02x:%02x:%02x"
#define MM_MAC_ADDR_VAL(p) (p)[0],(p)[1],(p)[2],(p)[3],(p)[4],(p)[5]
struct mesh_peer {
    uint8_t aek[32], my_nonce[32], peer_nonce[32];
    bool peer_nonce_valid;
    uint8_t peer_mgtk[16], peer_mgtk_rsc[8];
    bool peer_mgtk_valid;
    uint8_t peer_igtk[16], peer_igtk_ipn[6];
    uint16_t peer_igtk_id;
    bool peer_igtk_valid;
};
static struct { uint8_t mesh_mac[6]; } mesh_ctx;
static int decrypt_result, decrypt_calls;
static int mmint_aes_siv_decrypt(const uint8_t *key, size_t key_len,
    const uint8_t *crypt, size_t crypt_len, size_t n,
    const uint8_t **aad, const size_t *aad_len, uint8_t *out)
{
    (void)key; (void)key_len; (void)n; (void)aad; (void)aad_len;
    ++decrypt_calls;
    if (decrypt_result) return decrypt_result;
    memcpy(out, crypt + 16, crypt_len - 16);
    return 0;
}
'''
tests = r'''
#define CHECK(expr, name) do { if (!(expr)) { \
    fprintf(stderr, "FAIL: %s\n", name); return 1; } } while (0)
static uint8_t body[6 + 2 + 16 + 123];
static uint8_t sa[6] = {1,2,3,4,5,6};
static size_t fixture(size_t plaintext)
{
    memset(body, 0, sizeof(body));
    uint8_t *p = body + 6 + 2 + 16;
    p[0] = 139; p[1] = plaintext - 2;
    memset(p + 6, 0x11, 32); /* peer nonce */
    if (plaintext >= 98) {
        memset(p + 70, 0x22, 16); /* MGTK */
        memset(p + 86, 0x33, 8); /* replay counter */
    }
    if (plaintext >= 122) {
        p[98] = 4;
        memset(p + 100, 0x44, 6);
        memset(p + 106, 0x55, 16);
    }
    return 6 + 2 + 16 + plaintext;
}
int main(void)
{
    struct mesh_peer peer = {0};
    size_t n = fixture(122);
    CHECK(mesh_process_ampe(&peer, body, n, 6, 1, sa),
          "authenticated Open with 24-byte IGTK extension must be accepted");
    CHECK(peer.peer_nonce_valid && peer.peer_mgtk_valid,
          "accepted Open must install nonce and group-key metadata");
    CHECK(peer.peer_nonce[0] == 0x11 && peer.peer_mgtk[15] == 0x22 &&
          peer.peer_mgtk_rsc[7] == 0x33, "Open metadata offsets must be preserved");
    CHECK(peer.peer_igtk_valid && peer.peer_igtk_id == 4 &&
          peer.peer_igtk_ipn[5] == 0x44 && peer.peer_igtk[15] == 0x55,
          "authenticated IGTK ID/IPN/key must be retained at native offsets");
    memset(&peer, 0, sizeof(peer)); n = fixture(98);
    CHECK(mesh_process_ampe(&peer, body, n, 6, 1, sa), "legacy Open remains accepted");
    memset(&peer, 0, sizeof(peer)); n = fixture(70);
    CHECK(mesh_process_ampe(&peer, body, n, 6, 2, sa), "Confirm remains accepted");
    CHECK(peer.peer_nonce_valid && !peer.peer_mgtk_valid, "Confirm must not invent a group key");
    memset(&peer, 0, sizeof(peer)); n = fixture(123); decrypt_calls = 0;
    CHECK(!mesh_process_ampe(&peer, body, n, 6, 1, sa), "oversized plaintext must be rejected");
    CHECK(!decrypt_calls && !peer.peer_nonce_valid, "oversized frame must not decrypt or update state");
    n = fixture(122); decrypt_result = -1;
    CHECK(!mesh_process_ampe(&peer, body, n, 6, 1, sa), "failed AES-SIV verification must reject");
    CHECK(!peer.peer_nonce_valid && !peer.peer_mgtk_valid, "failed integrity must not update state");
    decrypt_result = 0; n = fixture(122);
    body[6 + 2 + 16 + 38] = 1; /* invalid nonzero echo of our nonce */
    CHECK(!mesh_process_ampe(&peer, body, n, 6, 1, sa), "wrong nonce echo must reject");
    CHECK(!peer.peer_nonce_valid, "wrong nonce must not update peer state");
    n = fixture(122); body[6 + 2 + 16] = 1;
    CHECK(!mesh_process_ampe(&peer, body, n, 6, 1, sa), "wrong element ID must reject");
    n = fixture(122); body[6 + 2 + 16 + 1] = 123;
    CHECK(!mesh_process_ampe(&peer, body, n, 6, 1, sa), "truncated declared element must reject");
    CHECK(!mesh_process_ampe(&peer, body, 10, 6, 1, sa), "truncated MIC must reject");
    memset(&peer, 0, sizeof(peer)); n = fixture(122);
    body[6 + 2 + 16 + 98] = 6;
    CHECK(!mesh_process_ampe(&peer, body, n, 6, 1, sa), "invalid IGTK ID must reject");
    CHECK(!peer.peer_nonce_valid && !peer.peer_igtk_valid, "invalid IGTK must not mutate state");
    n = fixture(121);
    CHECK(!mesh_process_ampe(&peer, body, n, 6, 1, sa), "truncated IGTK must reject");
    puts("PASS: real AMPE receiver accepts legacy/IGTK Opens and Confirm; rejects oversize, integrity, nonce and malformed frames");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="c6-ampe-test-") as tmp:
    c = Path(tmp) / "receiver.c"
    exe = Path(tmp) / "receiver"
    c.write_text(prefix + receiver + tests)
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
