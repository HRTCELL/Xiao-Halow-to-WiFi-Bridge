#!/usr/bin/env python3
"""Compile actual startup/pause helpers against host NVS call test doubles.

Exercises boot policy and storage call/error handling in auto-on, auto-off and
undefined-config builds. Does not assert physical NVS durability or run radios.
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = root / "firmware/c6-openmanet/main/app_main.c"
text = source.read_text()
start = text.index("static bool boot_paused(")
end = text.index("static void reboot_paused(", start)
helpers = text[start:end]
prefix = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int esp_err_t;
typedef unsigned nvs_handle_t;
#define ESP_OK 0
#define ESP_ERR_NVS_NOT_FOUND 1
#define ESP_FAIL 2
#define NVS_READONLY 0
#define NVS_READWRITE 1
static int ro_error, rw_error, read_error, set_error, commit_error;
static unsigned ro_calls, rw_calls, read_calls, set_calls, commit_calls, close_calls;
static bool exists, staged, opened, bad_access;
static uint8_t stored, pending, last_write;
static esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *h)
{
    if (strcmp(name, "c6_mesh") != 0 || opened) bad_access = true;
    int err;
    if (mode == NVS_READONLY) { ++ro_calls; err = ro_error; }
    else { ++rw_calls; err = rw_error; if (mode != NVS_READWRITE) bad_access = true; }
    if (err == ESP_OK) { *h = 17; opened = true; }
    return err;
}
static __attribute__((unused)) esp_err_t nvs_get_u8(nvs_handle_t h, const char *key, uint8_t *value)
{
    ++read_calls;
    if (h != 17 || !opened || strcmp(key, "paused") != 0) bad_access = true;
    if (read_error) return read_error;
    if (!exists) return ESP_ERR_NVS_NOT_FOUND;
    *value = stored;
    return ESP_OK;
}
static esp_err_t nvs_set_u8(nvs_handle_t h, const char *key, uint8_t value)
{
    ++set_calls; last_write = value;
    if (h != 17 || !opened || strcmp(key, "paused") != 0) bad_access = true;
    if (set_error) return set_error;
    staged = true; pending = value;
    return ESP_OK;
}
static esp_err_t nvs_commit(nvs_handle_t h)
{
    ++commit_calls;
    if (h != 17 || !opened || !staged) bad_access = true;
    if (commit_error) return commit_error;
    stored = pending; exists = true; staged = false;
    return ESP_OK;
}
static void nvs_close(nvs_handle_t h)
{
    ++close_calls;
    if (h != 17 || !opened) bad_access = true;
    opened = false; staged = false;
}
'''
tests = r'''
#define CHECK(expr, label) do { if (!(expr)) { \
    fprintf(stderr, "FAIL: %s\n", label); return 1; } } while (0)
static void reset(void)
{
    ro_error = rw_error = read_error = set_error = commit_error = 0;
    ro_calls = rw_calls = read_calls = set_calls = commit_calls = close_calls = 0;
    exists = staged = opened = bad_access = false;
    stored = pending = last_write = 0;
}
int main(void)
{
#if CONFIG_C6_MESH_AUTO_START
    reset(); ro_error = ESP_ERR_NVS_NOT_FOUND;
    CHECK(!boot_paused(), "auto cold boot without namespace must run");
    CHECK(ro_calls == 1 && !read_calls && !close_calls && !opened && !bad_access,
          "missing namespace must not read or close an unopened handle");
    reset();
    CHECK(!boot_paused(), "auto boot with unset paused key must run");
    CHECK(read_calls == 1 && close_calls == 1 && !opened && !bad_access,
          "missing key must still close its successfully opened handle");
    reset(); exists = true; stored = 1;
    CHECK(boot_paused(), "saved pause must override automatic start");
    CHECK(close_calls == 1 && !opened && !bad_access, "saved pause read must close handle");
    reset(); exists = true; stored = 0;
    CHECK(!boot_paused(), "saved run must permit automatic start");
    reset(); exists = true; stored = 2;
    CHECK(boot_paused(), "any nonzero saved value must remain paused");
    reset(); ro_error = ESP_FAIL;
    CHECK(boot_paused(), "namespace read error must fail paused");
    CHECK(!read_calls && !close_calls && !opened && !bad_access,
          "open error must not read or close an invalid handle");
    reset(); read_error = ESP_FAIL;
    CHECK(boot_paused(), "paused-key read error must fail paused");
    CHECK(close_calls == 1 && !opened && !bad_access, "key read error must close handle");
#else
    reset();
    CHECK(boot_paused(), "auto disabled or undefined must always boot paused");
    CHECK(!ro_calls && !read_calls && !close_calls, "auto disabled must not access NVS for boot policy");
    reset(); exists = true; stored = 0;
    CHECK(boot_paused(), "auto disabled must ignore saved run");
    CHECK(!ro_calls && !read_calls && !close_calls, "saved run must not trigger storage reads when disabled");
#endif
    reset();
    CHECK(save_pause(true) == ESP_OK, "stop must save pause successfully");
    CHECK(rw_calls == 1 && set_calls == 1 && commit_calls == 1 && close_calls == 1,
          "successful stop must open/write/commit/close exactly once");
    CHECK(exists && stored == 1 && last_write == 1 && !opened && !bad_access,
          "stop must encode pause as one using the local namespace/key");
#if CONFIG_C6_MESH_AUTO_START
    CHECK(boot_paused(), "successfully saved stop must survive a simulated reboot read");
#endif
    unsigned closes_before_start = close_calls;
    CHECK(save_pause(false) == ESP_OK, "start must clear saved pause successfully");
    CHECK(rw_calls == 2 && set_calls == 2 && commit_calls == 2 && close_calls == closes_before_start + 1,
          "successful start must also write/commit/close once");
    CHECK(stored == 0 && last_write == 0 && !opened && !bad_access,
          "start must encode run as zero");
#if CONFIG_C6_MESH_AUTO_START
    CHECK(!boot_paused(), "successfully saved start must survive a simulated reboot read");
#endif
    reset(); rw_error = ESP_FAIL;
    CHECK(save_pause(true) == ESP_FAIL, "write-open error must propagate");
    CHECK(rw_calls == 1 && !set_calls && !commit_calls && !close_calls && !bad_access,
          "failed write open must not write, commit or close invalid handle");
    reset(); set_error = ESP_FAIL;
    CHECK(save_pause(true) == ESP_FAIL, "pause write error must propagate");
    CHECK(set_calls == 1 && !commit_calls && close_calls == 1 && !opened && !bad_access,
          "failed pause write must skip commit but close handle");
    reset(); commit_error = ESP_FAIL;
    CHECK(save_pause(false) == ESP_FAIL, "commit error must propagate");
    CHECK(set_calls == 1 && commit_calls == 1 && close_calls == 1 && !opened && !bad_access,
          "commit failure must close handle and return failure");
    puts("PASS: real startup/pause helpers honor boot policy, explicit saved overrides, and NVS failure/close rules");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="c6-startup-policy-test-") as tmp:
    c = Path(tmp) / "startup.c"
    exe = Path(tmp) / "startup"
    c.write_text(prefix + helpers + tests)
    for name, defines in (
        ("undefined", []),
        ("disabled", ["-DCONFIG_C6_MESH_AUTO_START=0"]),
        ("enabled", ["-DCONFIG_C6_MESH_AUTO_START=1"]),
    ):
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", *defines, str(c), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
        print(f"Verified CONFIG_C6_MESH_AUTO_START {name}")
