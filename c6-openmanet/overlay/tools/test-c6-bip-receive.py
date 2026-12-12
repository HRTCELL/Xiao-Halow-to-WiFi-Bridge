#!/usr/bin/env python3
"""Exercise the native BIP receiver with key/MIC/replay test doubles.

Checks untrusted KeyID validation before assertion-bearing key access, and that
integrity/replay rejection stays enforced. Does not test the CMAC primitive.
No hardware, network access, credentials, or firmware build is involved.
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = root / "components/halow/components/mm-iot-sdk/framework/morselib/src/umac/supplicant_shim/bip.c"
text = source.read_text()
parser_start = text.index("static uint64_t parse_mmie_packet_number(")
parser_end = text.index("static void write_mmie_packet_number(", parser_start)
start = text.index("bool bip_is_valid(")
end = text.index("bool bip_generate_mmie(", start)
receiver = text[start:end]
prefix = r'''
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <endian.h>
#define AES128_BLOCK_SIZE 16
#define MIC_LENGTH 8
#define MAX_SUPPORTED_KEY_LEN 16
#define MMLOG_VRB(...) ((void)0)
#define MMLOG_DBG(...) ((void)0)
#define MMLOG_INF(...) ((void)0)
#define MMLOG_WRN(...) ((void)0)
enum umac_key_type { UMAC_KEY_TYPE_BLANK, UMAC_KEY_TYPE_PAIRWISE,
    UMAC_KEY_TYPE_GROUP, UMAC_KEY_TYPE_IGTK };
enum umac_key_rx_counter_space { UMAC_KEY_RX_COUNTER_SPACE_DEFAULT };
enum mmwlan_status { MMWLAN_SUCCESS, MMWLAN_ERROR };
struct umac_sta_data { int unused; };
struct dot11_hdr { uint8_t bytes[24]; };
struct dot11_ie_hdr { uint8_t element_id, length; };
struct __attribute__((packed)) dot11_ie_mmie {
    struct dot11_ie_hdr header;
    uint16_t key_id;
    uint8_t sequence_number[6], mic[8];
};
static struct dot11_ie_mmie element;
static uint8_t key[16];
static unsigned getter_calls, out_of_range_getters, mic_calls, replay_calls;
static uint8_t last_replay_key;
static uint64_t last_replay_ipn;
static bool missing_mmie, wrong_key_type, bad_replay;
static int mic_result;
static size_t installed_key_len;
static const struct dot11_ie_mmie *ie_mmie_find(const uint8_t *data, size_t len)
{
    (void)data; (void)len;
    return missing_mmie ? NULL : &element;
}
static enum umac_key_type umac_keys_get_key_type(struct umac_sta_data *stad, uint8_t id)
{
    (void)stad; ++getter_calls;
    if (id >= 6) {
        ++out_of_range_getters;
        return UMAC_KEY_TYPE_BLANK; /* native getter would assert here */
    }
    return wrong_key_type ? UMAC_KEY_TYPE_PAIRWISE : UMAC_KEY_TYPE_IGTK;
}
static size_t umac_keys_get_key_len(struct umac_sta_data *stad, uint8_t id)
{
    (void)stad; ++getter_calls;
    if (id >= 6) ++out_of_range_getters;
    return installed_key_len;
}
static const uint8_t *umac_keys_get_key_data(struct umac_sta_data *stad, uint8_t id)
{
    (void)stad; ++getter_calls;
    if (id >= 6) ++out_of_range_getters;
    return key;
}
static int bip_generate_mic(const uint8_t *k, const struct dot11_hdr *header,
    const uint8_t *data, size_t len, uint8_t *mic)
{
    (void)k; (void)header; (void)data; (void)len;
    ++mic_calls;
    memset(mic, 0xa5, 16);
    return mic_result;
}
static enum mmwlan_status umac_keys_check_and_update_rx_replay(
    struct umac_sta_data *stad, uint8_t id, uint64_t ipn,
    enum umac_key_rx_counter_space space)
{
    (void)stad; (void)space;
    ++replay_calls; last_replay_key = id; last_replay_ipn = ipn;
    return bad_replay ? MMWLAN_ERROR : MMWLAN_SUCCESS;
}
'''
tests = r'''
#define CHECK(expr, label) do { if (!(expr)) { \
    fprintf(stderr, "FAIL: %s\n", label); return 1; } } while (0)
static struct umac_sta_data stad;
static struct dot11_hdr header;
static void fixture(uint16_t id)
{
    memset(&element, 0, sizeof(element));
    element.key_id = htole16(id);
    for (unsigned i = 0; i < 6; ++i) element.sequence_number[i] = i + 1;
    memset(element.mic, 0xa5, sizeof(element.mic));
    getter_calls = out_of_range_getters = mic_calls = replay_calls = 0;
    last_replay_key = 0; last_replay_ipn = 0;
    missing_mmie = wrong_key_type = bad_replay = false;
    mic_result = 0; installed_key_len = 16;
}
static bool receive(void)
{
    return bip_is_valid(&stad, &header, (const uint8_t *)&element, sizeof(element));
}
int main(void)
{
    for (uint16_t id = 4; id <= 5; ++id) {
        fixture(id);
        CHECK(receive(), "valid IGTK KeyID 4/5 must pass MIC and replay verification");
        CHECK(getter_calls && !out_of_range_getters && mic_calls == 1 && replay_calls == 1,
              "valid key must reach both security gates without invalid native access");
        CHECK(last_replay_key == id && last_replay_ipn == UINT64_C(0x060504030201),
              "replay check must receive correct KeyID and little-endian six-byte IPN");
    }
    const uint16_t invalid_ids[] = {6, 0, 1, 2, 3, 255, 256, 260, 65535};
    for (size_t i = 0; i < sizeof(invalid_ids) / sizeof(invalid_ids[0]); ++i) {
        fixture(invalid_ids[i]);
        CHECK(!receive(), "received non-IGTK or wrapped KeyID must be rejected");
        CHECK(!getter_calls && !out_of_range_getters && !mic_calls && !replay_calls,
              "invalid received KeyID must be rejected before any native key getter");
    }
    fixture(4); element.mic[0] ^= 1;
    CHECK(!receive() && mic_calls == 1 && !replay_calls,
          "invalid MIC must reject before replay-counter update");
    fixture(5); bad_replay = true;
    CHECK(!receive() && mic_calls == 1 && replay_calls == 1,
          "valid MIC with replayed IPN must be rejected");
    fixture(4); mic_result = -1;
    CHECK(!receive() && !replay_calls, "MIC generation failure must reject before replay update");
    fixture(4); wrong_key_type = true;
    CHECK(!receive() && !mic_calls && !replay_calls, "wrong installed key type must reject");
    fixture(4); installed_key_len = 32;
    CHECK(!receive() && !mic_calls && !replay_calls, "unsupported BIP key length must reject");
    fixture(4); missing_mmie = true;
    CHECK(!receive() && !getter_calls && !mic_calls && !replay_calls,
          "missing MMIE must reject before native key access");
    puts("PASS: real BIP receiver bounds received KeyIDs before native getters and enforces MIC/replay rejection");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="c6-bip-receive-test-") as tmp:
    c = Path(tmp) / "receiver.c"
    exe = Path(tmp) / "receiver"
    c.write_text(prefix + text[parser_start:parser_end] + receiver + tests)
    subprocess.run(["cc", "-D_DEFAULT_SOURCE", "-std=c11", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
