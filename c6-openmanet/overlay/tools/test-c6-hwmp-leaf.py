#!/usr/bin/env python3
"""Exercise the real HWMP transmit gate with host-side frame/peer test doubles.

Checks leaf-mode target replies and forwarding boundaries, not radio framing,
management protection, or gateway behavior. No hardware or credentials needed.
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = root / "components/halow/components/mm-iot-sdk/framework/morselib/src/umac/mesh/umac_mesh.c"
text = source.read_text()
params_start = text.index("struct hwmp_frame_params\n")
params_end = text.index("};", params_start) + 2
start = text.index("static void umac_mesh_tx_hwmp(")
end = text.index("/* Originate a PREQ", start)
transmitter = text[start:end]
prefix = r'''
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define MMWLAN_MAC_ADDR_LEN 6
#define HWMP_MPATH_PREQ 0
#define HWMP_MPATH_PREP 1
#define HWMP_MPATH_RANN 2
struct umac_data { int unused; };
struct consbuf { int unused; };
struct umac_sta_data { int id; };
struct mmdrv_tx_metadata { uint16_t vif_id; };
struct mmpkt { struct mmdrv_tx_metadata metadata; };
static struct umac_sta_data common_stad = {1}, peer_stad = {2};
static struct {
    bool active;
    struct umac_sta_data *common_stad;
    uint8_t mesh_mac[6];
    uint16_t vif_id;
} mesh_ctx;
static bool g_mesh_multihop, established, fail_build;
static int builds, transmits;
static struct umac_sta_data *last_tx_stad;
static struct umac_data umacd;
static struct mmpkt packet;
static const uint8_t peer_mac[6] = {2,0,0,0,0,2};
static const uint8_t other_mac[6] = {2,0,0,0,0,3};
static const uint8_t broadcast[6] = {255,255,255,255,255,255};
static bool mm_mac_addr_is_multicast(const uint8_t *mac) { return (mac[0] & 1) != 0; }
static struct umac_data *umac_data_get_umacd(void) { return &umacd; }
static struct umac_sta_data *umac_mesh_get_peer_stad(const uint8_t *mac)
{
    return mac != NULL && established && memcmp(mac, peer_mac, 6) == 0 ? &peer_stad : NULL;
}
static void umac_mesh_build_hwmp(struct umac_data *u, struct consbuf *b, void *p)
{
    (void)u; (void)b; (void)p;
}
static struct mmpkt *build_mgmt_frame(struct umac_data *u,
    void (*builder)(struct umac_data *, struct consbuf *, void *), void *params)
{
    (void)u; (void)builder; (void)params;
    ++builds;
    return fail_build ? NULL : &packet;
}
static struct mmdrv_tx_metadata *mmdrv_get_tx_metadata(struct mmpkt *p)
{
    return &p->metadata;
}
static int umac_datapath_tx_mgmt_frame(struct umac_sta_data *stad, struct mmpkt *p)
{
    (void)p;
    ++transmits;
    last_tx_stad = stad;
    return 0;
}
'''
tests = r'''
#define CHECK(expr, label) do { if (!(expr)) { \
    fprintf(stderr, "FAIL: %s\n", label); return 1; } } while (0)
static struct hwmp_frame_params prep(void)
{
    mesh_ctx.active = true;
    mesh_ctx.common_stad = &common_stad;
    memset(mesh_ctx.mesh_mac, 0, 6);
    mesh_ctx.mesh_mac[0] = 2; mesh_ctx.mesh_mac[5] = 1;
    mesh_ctx.vif_id = 7;
    g_mesh_multihop = false;
    established = true;
    fail_build = false;
    builds = transmits = 0;
    last_tx_stad = NULL;
    memset(&packet, 0, sizeof(packet));
    struct hwmp_frame_params p = { .action = HWMP_MPATH_PREP, .da = peer_mac };
    memcpy(p.target_addr, mesh_ctx.mesh_mac, 6);
    memcpy(p.orig_addr, peer_mac, 6);
    return p;
}
int main(void)
{
    struct hwmp_frame_params p = prep();
    umac_mesh_tx_hwmp(&p);
    CHECK(builds == 1 && transmits == 1, "leaf must send local-target PREP to established peer");
    CHECK(last_tx_stad == &peer_stad && packet.metadata.vif_id == 7,
          "local PREP must use peer stad and mesh VIF metadata");

    p = prep(); p.action = HWMP_MPATH_PREQ; p.da = broadcast;
    umac_mesh_tx_hwmp(&p);
    CHECK(!builds && !transmits, "leaf must not originate or forward PREQ");
    p = prep(); p.action = HWMP_MPATH_RANN; p.da = broadcast;
    umac_mesh_tx_hwmp(&p);
    CHECK(!builds && !transmits, "leaf must not originate or forward RANN");
    p = prep(); memcpy(p.target_addr, other_mac, 6);
    umac_mesh_tx_hwmp(&p);
    CHECK(!builds && !transmits, "leaf must not forward another target's PREP");
    p = prep(); established = false;
    umac_mesh_tx_hwmp(&p);
    CHECK(!builds && !transmits, "leaf must not reply to an unestablished peer");
    p = prep(); p.da = other_mac;
    umac_mesh_tx_hwmp(&p);
    CHECK(!builds && !transmits, "leaf must not reply to an unknown peer");
    p = prep(); p.da = NULL;
    umac_mesh_tx_hwmp(&p);
    CHECK(!builds && !transmits, "leaf must not reply without a destination");
    p = prep(); p.da = broadcast;
    umac_mesh_tx_hwmp(&p);
    CHECK(!builds && !transmits, "leaf target PREP must not be broadcast");

    p = prep(); g_mesh_multihop = true; p.action = HWMP_MPATH_PREQ; p.da = broadcast;
    umac_mesh_tx_hwmp(&p);
    CHECK(builds == 1 && transmits == 1 && last_tx_stad == &common_stad,
          "multihop broadcast PREQ behavior must remain enabled");
    p = prep(); g_mesh_multihop = true; p.action = HWMP_MPATH_RANN; p.da = broadcast;
    umac_mesh_tx_hwmp(&p);
    CHECK(builds == 1 && transmits == 1, "multihop RANN behavior must remain enabled");
    p = prep(); g_mesh_multihop = true; memcpy(p.target_addr, other_mac, 6);
    umac_mesh_tx_hwmp(&p);
    CHECK(builds == 1 && transmits == 1 && last_tx_stad == &peer_stad,
          "multihop forwarded PREP behavior must remain enabled");

    p = prep(); mesh_ctx.active = false;
    umac_mesh_tx_hwmp(&p);
    CHECK(!builds && !transmits, "inactive mesh must not build or transmit");
    p = prep(); mesh_ctx.common_stad = NULL;
    umac_mesh_tx_hwmp(&p);
    CHECK(!builds && !transmits, "missing common stad must prevent transmission");
    p = prep(); fail_build = true;
    umac_mesh_tx_hwmp(&p);
    CHECK(builds == 1 && !transmits, "failed frame build must not transmit");
    puts("PASS: real HWMP gate permits established local leaf PREP only; preserves multihop and failure guards");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="c6-hwmp-leaf-test-") as tmp:
    c = Path(tmp) / "transmitter.c"
    exe = Path(tmp) / "transmitter"
    c.write_text(prefix + text[params_start:params_end] + transmitter + tests)
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
