# C6 OpenMANET code map

Verified 2026-12-11. This is a board/application integration port, not a new
implementation of Linux mesh or BATMAN algorithms.

References:

- Rimba: bd296b5f4e18c96ba954d13888431290d49f2f57.
- halow: b9907a948a63acd55e525a3dd3348c6806994dfc, with the local passphrase API
  change described below. Its existing Linux mesh mapping remains in
  [rimba-mesh-80211s-code-map.md](rimba-mesh-80211s-code-map.md).
- Digitalhour/ESP32-openmanet-experment:
  2fe3ce89d4a787ad2b5d41c2729f283b0edcbf2b, firmware/hopnode/main/batadv.c.
  Its [Linux protocol provenance](https://github.com/Digitalhour/ESP32-openmanet-experment/blob/2fe3ce89d4a787ad2b5d41c2729f283b0edcbf2b/docs/batman-adv-on-esp32.md)
  is retained; this port has not independently re-audited every Linux wire field.

## Application / Ethernet integration

| Local definition | Reference / role |
| --- | --- |
| firmware/c6-openmanet/main/app_main.c:122 app_main | Direct mmhal_init/mmwlan_init and regulatory setup from halow's mmhalow_init; avoids booting a temporary station interface before mesh. Native NVS startup policy preserves explicit pause across reset. |
| app_main.c:114 __wrap_mmhal_wlan_hard_reset | Digitalhour mesh.c:295 wrapper, same 8000 ms low / 250 ms settle. |
| node_bridge.c:32 link_send | mmwlan_tx, the existing public Ethernet TX API. No new 802.11 framing. |
| node_bridge.c:39 mesh_rx, :56 rx_worker | mmwlan_register_rx_cb split Ethernet header/payload; bounded nonblocking callback queue, BATMAN called only from worker. |
| node_bridge.c:68 bat_deliver | Native IDF wlanif.c:146 wlanif_input consumes the L2 buffer even on error; caller does not free again. |
| node_bridge.c:77 bat_transmit, :89 bat_attach | Digitalhour hop_main.c custom bat0 driver pattern, transmit via batadv_tx. |
| node_bridge.c:100 got_ip | ESP-IDF IP_EVENT_STA_GOT_IP filtered by the custom BAT0 netif; DHCP is lwIP, not Linux DHCP/netlink. |
| node_bridge.c:117 ap_started, :132 start_ap | ESP-IDF native SoftAP and esp_netif_napt_enable, existing C6 NVS AP credentials; explicit XIAO RF-switch setup from Seeed board guide. |
| node_bridge.c:183 node_bridge_start | Connect existing BATMAN implementation to one encrypted HaLow hard interface and an independent bat0 MAC. |
| node_bridge.c:218 node_bridge_set_link | esp_netif_action_connected/disconnected, keyed to established mesh peers. |

## BATMAN implementation (copied unchanged)

Both local and reference paths are firmware/*/main/batadv.c. Verified byte-identical
with cmp after copying.

| Local definition | Reference definition |
| --- | --- |
| :501 send_elp | :501 send_elp |
| :824 process_elp | :824 process_elp |
| :889 process_ogm2 | :889 process_ogm2 |
| :1405 batadv_rx | :1405 batadv_rx |
| :1423 batadv_tx | :1423 batadv_tx |
| :1619 batadv_start | :1619 batadv_start |

## Mesh API changes and deliberate differences

mmwlan_mesh_args now contains a 64-byte passphrase field. mmwlan_mesh_start
(:3917 in the local umac_mesh.c) rejects an unterminated field, copies the key
into session context, and mesh_sae_start (:963) uses that context. Existing
example callers retain their legacy default if the field is empty; the C6 app
requires a private nonempty credential at compile time. No key is logged.

mmwlan_mesh_set_multihop (:569) is disabled: the 802.11s layer supplies direct
encrypted peering while BATMAN_V chooses multi-hop routes. This differs from
Rimba's standalone HWMP example and matches the reference hopnode layering.
TX is rejected until an established peer exists. The client AP starts only
after the existing mesh provides a DHCP lease, and uses NAT rather than a flat
client Ethernet bridge. No openmanetd/alfred service or multicast relay is added.

## Verification limits

Build and no-radio AES-CCM KAT passed on C6. Subsequent December 12 tests
verified encrypted peering, BATMAN interoperability, DHCP, AP startup and
bidirectional ICMP. Automatic reset recovery and owner Wi-Fi association also
passed. Client internet/NAPT traffic, full-size/multicast traffic, complete
PMF/BIP parity and independent on-air bytes remain unverified. No spare monitor
radio was available; the production gateway was not reconfigured.

## H2E and exact channel matching (continuation)

Verified 2026-12-11, same source revisions as above. Paths below are relative to
components/halow/components/mm-iot-sdk/framework unless noted.

| Local definition | Native hostap / Linux reference |
| --- | --- |
| src/hostap/mesh_sae.c:41 mesh_sae_build_commit | src/hostap/src/common/sae.c:1113 sae_derive_pt, :1384 sae_prepare_commit_pt; native AP uses the same pair in ieee802_11.c:881/:901. |
| src/hostap/mesh_sae.c:86 mesh_sae_process_commit | Native sae_parse_commit with the prepared instance's h2e flag. |
| src/hostap/mesh_sae.c:115 mesh_sae_validate_commit | Native sae_parse_commit on a scratch instance, selecting H2E from session policy. |
| morselib/src/umac/mesh/umac_mesh.c:149 mesh_sae_commit_status | Native src/ap/ieee802_11.c:969 auth_sae_send_commit selects status 126 for H2E; confirmations keep status 0. |
| umac_mesh.c:154 mmwlan_mesh_sae_selftest | Two-party native commit/process/confirm/key derivation, then reject corrupted confirmation; no Linux reimplementation. |
| umac_mesh.c:142 umac_mesh_bootstrap_peer | Runs existing mmwlan_mesh_peer_open on the UMAC event loop for an optional configured neighbor. |

Channel configuration now uses the existing interface/regulatory helpers to
select the gateway's 1 MHz primary at index 0 inside 2 MHz operation. The S1G
Operation IE follows that programmed context. mesh_channel.h's Frame Control
BSS bandwidth encoder matches the actual Linux 1.16.4 table at
MorseMicro/morse_driver dot11ah/dot11ah.h:277..316, revision
7f95fe37750a09259b4d2988a9cf22df60f76fdf. Nine host comparisons PASS. Wildcard
SSID is emitted in Linux's mesh beacon IE order. No on-air byte parity claimed.

## December 12 receive-policy corrections

Verified 2026-12-12. Native hostap paths remain relative to the same framework.

| Local definition | Native reference / evidence |
| --- | --- |
| firmware/c6-openmanet/main/app_main.c:187 SAE PWE selection | wpa_supplicant/mesh_rsn.c:340 mesh_rsn_build_sae_commit calls legacy sae_prepare_commit at :365. Gateway RX Commits use status 0, independent of global sae_pwe. |
| morselib/src/umac/mesh/umac_mesh.c:1908 mesh_process_ampe | wpa_supplicant/mesh_rsn.c:658 mesh_rsn_process_ampe, :814 IGTK KeyID parse; protect_frame at :622 appends IGTK Key ID/IPN/key. Scratch accepts 98-byte base Open plus 24-byte IGTK extension, preserving AES-SIV and nonce checks. |
| umac_mesh.c:1713 umac_mesh_peer_secure_estab | wpa_supplicant/mesh_mpm.c:916 mesh_mpm_plink_estab, :945 peer IGTK install. Native UMAC peer keychain receives ID4/5 and authenticated IPN once at ESTAB; peer requires protected robust unicast management. |
| umac_mesh.c:2532 umac_mesh_tx_hwmp | Local leaf-mode integration correction: allow only local-target PREP toward ESTAB peer, preserving no relay/originated PREQ/RANN. Native mac80211 requires a route even to direct mesh peers. |
| morselib/src/umac/supplicant_shim/bip.c:83 bip_is_valid | Existing native BIP MIC and replay validation; validates full received KeyID as 4/5 before key getters. |

The generated C6 diagnostics symbol must be present; adding Kconfig symbols
requires CMake rediscovery rather than only recompiling existing sources.
tools/test-c6-ampe-receive.py compiles the real receiver with a decrypt test
double to check bounds and state updates. Hardware now proves both-endpoint
ESTAB, BATMAN_V, DHCP, AP startup and bidirectional ICMP. Peer IGTK is now used
for native receive BIP and protected robust unicast management. Full BIP/PMF
parity is not proven: own IGTK advertisement/transmit and the broad mesh-action
receive exemption remain tracked, along with independent on-air verification.
