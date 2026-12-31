const { chromium } = require("playwright-core");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { gunzipSync } = require("node:zlib");
const { test, before, after } = require("node:test");
const origin = "http://ups.test";
const system = {
  wifi_ssid: "test",
  wifi_pass: "***",
  mqtt_enabled: false,
  volume_level: 15,
  led_brightness: 30,
  hid_report_mode: 1,
};
const bms = {
  chemistry: "ncm",
  cell_count: 4,
  nominal_capacity_mAh: 3000,
  cell_ov_threshold: 4210,
  cell_uv_threshold: 3000,
  cell_ov_recover: 4180,
  cell_uv_recover: 3050,
  max_charge_current: 1000,
  max_discharge_current: 2000,
  short_circuit_threshold: 16000,
  temp_overheat_threshold: 65,
  balancing_enabled: true,
  balancing_voltage_diff: 15,
};
const power = {
  max_charge_current: 1000,
  charge_voltage_limit: 16600,
  charge_soc_start: 40,
  charge_soc_stop: 95,
  max_discharge_current: 2000,
  discharge_soc_stop: 10,
  vsys_min_mV: 8960,
  over_current_threshold: 4500,
  over_temp_threshold: 70,
  charge_temp_high_limit: 45,
  charge_temp_low_limit: 0,
  charging_windows: [],
};
let browser;
before(async () => {
  browser = await chromium.launch({
    channel: process.env.UI_BROWSER || "chrome",
    headless: true,
  });
});
after(async () => browser?.close());

async function open(t, mode = "normal", route = "/", bootstrap = {}) {
  const errors = [],
    posts = [];
  const page = await browser.newPage({ viewport: { width: 375, height: 800 } });
  page.setDefaultTimeout(3500);
  page.on("pageerror", (e) => errors.push(e.message));
  page.on("console", (m) => {
    if (m.type() === "error") errors.push(m.text());
  });
  page.on("dialog", (d) => d.accept());
  t.after(async () => {
    await page.close();
    assert.deepEqual(errors, []);
  });
  await page.route("**/*", (r) => {
    const req = r.request(),
      url = new URL(req.url()),
      file = url.pathname.slice(1);
    if (url.protocol === "file:") return r.continue();
    assert.equal(url.origin, origin);
    if (["", "config", "update", "app.css", "app.js"].includes(file))
      return r.fulfill({
        path: path.join(__dirname, file.includes(".") ? file : "index.html"),
      });
    if (req.method() === "POST") {
      posts.push([
        url.pathname,
        file === "firmware"
          ? req.postData()
          : req.postData()
            ? req.postDataJSON()
            : null,
      ]);
      return r.fulfill({ json: { success: true } });
    }
    const replies = {
      "api/bootstrap": {
        mode,
        lang: "en",
        system,
        bms,
        power,
        has_credentials: mode === "normal" || mode === "login",
        firmware_version: "1.2.3",
        new_board: true,
        ...bootstrap,
      },
      "api/calibration": {
        success: true,
        calibration: [100, 101, 102, 103, 104, 105, 106],
      },
      "api/log-files": {
        success: true,
        files: [{ name: "/log/<b>X</b>.log", size: 99 }],
      },
      "api/webhook": { global_enabled: true, endpoints: [] },
      "api/webhook/presets": {
        presets: [
          {
            id: 0,
            title: "<b>Alert</b>",
            trigger_type: 1,
            source: 1,
            compare_op: 3,
            threshold: 0,
            alert_level: 1,
          },
        ],
      },
    };
    assert.ok(file in replies, file);
    return r.fulfill({ json: replies[file] });
  });
  const sockets = [];
  await page.routeWebSocket("**/ws*", (socket) => {
    sockets.push(socket);
    assert.equal(new URL(socket.url()).search, "");
    socket.send(
      JSON.stringify({
        power_mode: 0,
        bms: {
          soc: 75,
          soc_error_est: 6,
          cell_voltages: [3870, 3871, 3871, 3871],
          bq76920_registers: Array(12).fill(1),
        },
        power: {
          output_power: 19.5,
          ac_present: true,
          chip_variant: 1,
          bq24780s_registers: Array(12).fill(2),
        },
        system: { wifi_ssid: "UPS" },
        tips: [{ msg: "<img src=x>" }],
      }),
    );
  });
  await page.goto(
    mode === "offline"
      ? pathToFileURL(path.join(__dirname, "index.html")).href
      : origin + route,
  );
  await page.waitForSelector(
    `body[data-mode="${mode === "offline" ? "normal" : mode}"]`,
  );
  return { page, posts, sockets };
}

test("disconnect checks bootstrap before reconnecting or requiring login", async (t) => {
  const { page, sockets } = await open(t);
  await page.waitForSelector("#cells .cell");
  let checks = 0;
  await page.route("**/api/bootstrap", (r) =>
    r.fulfill({ json: { mode: ++checks === 1 ? "normal" : "login" } }),
  );
  await sockets[0].close();
  await page.waitForSelector("#wsSt.fail");
  await page.waitForSelector("#wsSt.ok");
  assert.equal(checks, 1);
  assert.equal(sockets.length, 2);
  await sockets[1].close();
  await page.waitForSelector("#account");
  assert.equal(checks, 2);
  assert.match(await page.innerText("#authMessage"), /Session expired/);
  assert.equal(await page.isVisible("#tipBar"), false);
  assert.equal(await page.isVisible(".ct"), false);
  await page.click("#language");
  assert.match(await page.innerText("#authMessage"), /登录已失效/);
});

test("401 distinguishes protected requests from invalid login credentials", async (t) => {
  const { page } = await open(t);
  await page.evaluate(() => {
    window.fetch = async () => new Response("Unauthorized", { status: 401 });
  });
  await page.evaluate(() => loadLogFiles());
  assert.match(await page.innerText("#authMessage"), /Session expired/);
  assert.doesNotMatch(await page.innerText("body"), /Incorrect username/);
  await page.fill("#username", "admin");
  await page.fill("#password", "incorrect");
  await page.click("#signIn");
  await page.getByText("Incorrect username or password").waitFor();
});

test("calibration warning accepts both telemetry formats", async (t) => {
  const { page, sockets } = await open(t);
  await page.click(".side [data-i18n=navBms]");
  await page.waitForSelector("#socCalHint");
  for (const [bms, visible] of [
    [{ soc_error_est: 5 }, false],
    [{ cal_due: true }, true],
    [{ cal_due: false }, false],
    [{ cal_due: 1 }, true],
    [{ soc_error_est: null }, false],
    [{ soc_error_est: 5.1 }, true],
  ]) {
    sockets[0].send(JSON.stringify({ bms, power: {}, system: {} }));
    await page.waitForSelector("#socCalHint", {
      state: visible ? "visible" : "hidden",
    });
  }
});

for (const [tab, action, path] of [
  ["shipping", "enterShipMode", "shipmode"],
  ["calibration", "resetBatteryData", "reset-data"],
]) {
  test(`${action} requires an explicit acknowledgement`, async (t) => {
    const { page } = await open(t, "normal", "/config");
    await page.click(`[data-tab=${tab}]`);
    const button = `[onclick="${action}()"]`;
    for (const body of [
      "<html>",
      "{}",
      '{"success":"true"}',
      '{"success":false}',
    ]) {
      await page.route(`**/bms/${path}`, (r) => r.fulfill({ body }), {
        times: 1,
      });
      await page.click(button);
      await page.waitForSelector(".toast.error");
      assert.equal(await page.locator(".toast.success").count(), 0);
      if (tab === "calibration")
        assert.match(
          await page.innerText("#resetBmsStatus"),
          /not acknowledged/,
        );
      await page.evaluate(() =>
        document.getElementById("toastBox").replaceChildren(),
      );
    }
    await page.click(button);
    assert.match(
      await page.innerText(".toast.success"),
      /request received by the device/,
    );
    if (tab === "calibration")
      assert.match(await page.innerText("#resetBmsStatus"), /request received/);
    await page.click("#language");
    await page.click(button);
    await page
      .locator(".toast.success")
      .filter({ hasText: "设备已接收" })
      .waitFor();
  });
}

test("logout stays on dashboard after network or server failure", async (t) => {
  const { page } = await open(t);
  await page.evaluate(() => {
    const original = window.fetch;
    let count = 0;
    window.fetch = (url, options) => {
      if (url === "/api/auth/logout") {
        count++;
        if (count === 1) return Promise.reject(new TypeError("offline"));
        if (count === 2)
          return Promise.resolve(new Response("{}", { status: 503 }));
        if (count === 3)
          return Promise.resolve(new Response('{"success":false}'));
      }
      return original(url, options);
    };
  });
  for (const msg of ["Network error", "HTTP 503", "Request not acknowledged"]) {
    await page.click("[data-i18n=btnLogout]");
    await page.locator(".toast.error").filter({ hasText: msg }).waitFor();
    assert.ok(await page.isVisible(".ct"));
  }
  await page.click("[data-i18n=btnLogout]");
  await page.waitForSelector("#account");
  assert.equal(await page.innerText("#authMessage"), "");
});

test("gzip payloads and routes match static files", () => {
  const header = fs.readFileSync(
    path.join(__dirname, "../main/http/ui_assets.h"),
    "ascii",
  );
  for (const file of ["index.html", "app.css", "app.js"]) {
    const name = "ui_" + file.replace(".", "_");
    const bytes = header
      .split(`${name}[] = {`)[1]
      .split("};")[0]
      .match(/0x[\da-f]+/g)
      .map(Number);
    assert.equal(
      gunzipSync(Buffer.from(bytes)).toString(),
      fs
        .readFileSync(path.join(__dirname, file), "utf8")
        .replaceAll("\r\n", "\n"),
    );
  }
  assert.deepEqual(
    Array.from(header.matchAll(/\{"(\/[^" ]*)",/g), (m) => m[1]),
    ["/", "/config", "/update", "/app.css", "/app.js"],
  );
});

test("offline preview and language toggle", async (t) => {
  const { page } = await open(t, "offline");
  assert.match(await page.innerText("#wsSt"), /离线/);
  await page.click("#language");
  assert.match(await page.innerText("#wsSt"), /Offline/);
  assert.ok(await page.isDisabled("#cfgSaveBtn"));
});

for (const mode of ["login", "setup"])
  test(mode, async (t) => {
    const { page, posts } = await open(t, mode);
    await page.fill("#username", "admin");
    await page.fill("#password", "abcdefgh");
    if (mode === "setup") {
      await page.fill("#confirmPass", "mismatch");
      await page.click("#signIn");
      assert.equal(posts.length, 0);
      await page.fill("#confirmPass", "abcdefgh");
    }
    await Promise.all([
      page.waitForResponse("**/api/auth/" + mode),
      page.click("#signIn"),
    ]);
    assert.deepEqual(posts[0], [
      "/api/auth/" + mode,
      { username: "admin", password: "abcdefgh" },
    ]);
  });

test("wizard sends static IP and chemistry defaults", async (t) => {
  const { page, posts } = await open(t, "wizard");
  for (const [key, val] of Object.entries({
    "wifi-ssid": "my wifi",
    "auth-user": "admin",
    "auth-pass": "abcdefgh",
    "auth-pass2": "abcdefgh",
  }))
    await page.fill("#wz-" + key, val);
  await page.click("#wz-next");
  await page.selectOption("#wz-ip-mode", "static");
  await page.fill("#wz-static-ip-addr", "192.168.2.2");
  await page.click("#wz-next");
  await page.selectOption("#wz-chemistry", "lifepo4");
  await page.fill("#wz-capacity", "2000");
  for (let i = 0; i < 3; i++) await page.click("#wz-next");
  await page.waitForSelector("#wz-reboot-count");
  assert.equal(posts[0][1].system.use_static_ip, true);
  assert.equal(posts[0][1].bms.cell_ov_threshold, 3650);
});

test("wizard keeps an existing account", async (t) => {
  const { page, posts } = await open(t, "wizard", "/", {
    has_credentials: true,
  });
  assert.equal(await page.isVisible("#wizardAccount"), false);
  await page.fill("#wz-wifi-ssid", "network");
  await page.click("#wz-next");
  await page.click("#wz-next");
  await page.fill("#wz-capacity", "2500");
  for (let i = 0; i < 3; i++) await page.click("#wz-next");
  await page.waitForSelector("#wz-reboot-count");
  assert.equal("auth" in posts[0][1], false);
  assert.equal(posts[0][1].power.charge_voltage_limit, 12450);
});

test("malformed calibration blocks save until a successful reload", async (t) => {
  const { page } = await open(t, "normal", "/config");
  await page.route(
    "**/api/calibration",
    (r) => r.fulfill({ json: { success: true, calibration: [20] } }),
    { times: 1 },
  );
  await page.click("[data-tab=calibration]");
  await page.waitForSelector("#calRetry");
  assert.ok(await page.isDisabled("#calSave"));
  await page.click("#calRetry");
  await page.waitForSelector("#cal_6");
  assert.equal(await page.isDisabled("#calSave"), false);
});

test("dashboard, files, registers, translations and small screens", async (t) => {
  const { page } = await open(t);
  await page.waitForSelector("#cells .cell");
  assert.equal(await page.locator("#cells .cell").count(), 4);
  assert.equal(await page.innerText("#watts"), "19.5 W");
  assert.equal(await page.locator("#tipBar img").count(), 0);
  assert.ok(await page.isVisible("#tipBar"));
  await page.click("#p-status summary");
  await page.click('[onclick="loadLogFiles()"]');
  assert.match(await page.getAttribute("#logFileList a", "href"), /%3Cb%3E/);
  assert.deepEqual(
    await page.evaluate(() =>
      Array.from(
        document.querySelectorAll("[data-i18n]"),
        (el) => el.dataset.i18n,
      ).filter((k) => k && (!LANG_DATA.en[k] || !LANG_DATA.zh[k])),
    ),
    [],
  );
  for (const panel of ["Bms", "Power", "Webhook", "Config", "Ota", "Status"]) {
    await page.click(`[data-i18n="nav${panel}"]`);
    if (["Bms", "Power"].includes(panel)) {
      await page.click(`#${panel.toLowerCase()}Regs summary`);
      const grid = page.locator(`#${panel.toLowerCase()}Regs .grid`);
      await grid.locator(".card").first().waitFor();
      assert.equal(await grid.locator(".card").count(), 12);
      assert.doesNotMatch(await grid.innerText(), /[一-龥]/);
    }
    assert.ok(
      await page.evaluate(
        () => document.documentElement.scrollWidth <= innerWidth,
      ),
      panel,
    );
  }
  await page.click("#language");
  assert.match(await page.innerText("#sectionTitle"), /状态概览/);
});

test("config, chemistry, windows and calibration", async (t) => {
  const { page, posts } = await open(t, "normal", "/config");
  for (const tab of [
    "system",
    "hardware",
    "bms",
    "power",
    "auth",
    "shipping",
    "windows",
  ]) {
    await page.click(`[data-tab="${tab}"]`);
    assert.ok(
      await page.evaluate(
        () => document.documentElement.scrollWidth <= innerWidth,
      ),
      tab,
    );
    if (tab === "bms") await page.selectOption("#bchem", "lifepo4");
  }
  await page.click("#ab");
  await page.click('#wc input[data-db="2"]');
  await page.click("#cfgSaveBtn");
  await page.waitForSelector(".toast.success");
  assert.equal(posts[0][1].power.charging_windows[0].day_mask, 2);
  assert.equal(posts[0][1].power.charge_voltage_limit, 14400);
  await page.click('[data-tab="calibration"]');
  await page.waitForSelector("#cal_6");
  await Promise.all([
    page.waitForResponse("**/api/calibration"),
    page.click("#calSave"),
  ]);
  assert.deepEqual(
    posts.at(-1)[1].calibration,
    [100, 101, 102, 103, 104, 105, 106],
  );
});

test("webhook preset and save", async (t) => {
  const { page, posts } = await open(t);
  await page.click("[data-i18n=navWebhook]");
  await page.click("#wh_add_btn");
  await page.fill(".wh-ep-url", "https://example.invalid/{key}");
  await page.click("[data-i18n=whAddTrigger]");
  await page.selectOption(".wh-trig-preset", "0");
  await page.click("[data-i18n=whApplyPreset]");
  assert.equal(await page.inputValue(".wh-trig-title-input"), "<b>Alert</b>");
  assert.ok(
    await page.evaluate(
      () => document.documentElement.scrollWidth <= innerWidth,
    ),
  );
  await Promise.all([
    page.waitForResponse("**/api/webhook"),
    page.click("#whSaveBtn"),
  ]);
  await page.waitForSelector(".toast.success");
  assert.equal(posts.at(-1)[1].endpoints[0].triggers[0].compare_op, 3);
});

test("OTA file selection, rejection and multipart upload", async (t) => {
  const { page, posts } = await open(t, "normal", "/update");
  const file = (name) =>
    page.setInputFiles("#fwFile", {
      name,
      mimeType: "application/octet-stream",
      buffer: Buffer.from("sample"),
    });
  await file("ok.bin");
  await file("bad.txt");
  assert.ok(await page.isDisabled("#upBtn"));
  await file("ok.bin");
  await page.click("#upBtn");
  await page.waitForSelector("#stMsg.ok");
  assert.ok(await page.isVisible("#prgC"));
  assert.match(posts[0][1], /name="firmware"; filename="ok.bin"/);
});
