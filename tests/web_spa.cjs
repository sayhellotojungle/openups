const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const {pathToFileURL} = require('node:url');
const {execFileSync} = require('node:child_process');

const read = file => fs.readFileSync(path.join(__dirname, '..', 'src', file), 'utf8');
const cpp = read('web_server.cpp');
const blocks = {};
for (const name of ['page', 'css', 'js']) {
  const source = read(`templates/${name}_templates.h`);
  for (const [, key, value] of source.matchAll(/const char (\w+)\[\] PROGMEM = R"rawliteral\(([\s\S]*?)\)rawliteral";/g)) {
    blocks[key] = value;
  }
}
const page = blocks.SPA_PAGE_TEMPLATE;
const names = new Set([...cpp.matchAll(/PH\("(\w+)"/g)].map(m => m[1]));
const placeholder = /%([A-Z_0-9]+)%/g;
for (const [, key] of page.matchAll(placeholder)) assert(names.has(key), key);
const renderer = cpp.slice(cpp.indexOf('struct SpaRenderState'), cpp.indexOf('void WebServer::handleSaveConfig'));
assert.match(renderer, /snapshotConfigurations\([^)]+\);\s*memcpy\(windows, power\.charging_windows, sizeof\(windows\)\)/);
assert.match(renderer, /windowIndex = UINT8_MAX;[\s\S]*windows\[windowIndex\][\s\S]*PH\("WINDOWS", windowIndex = 0;/);
assert.doesNotMatch(renderer, /pwr->charging_window/);
assert.match(renderer, /heap_caps_get_free_size[\s\S]*heap_caps_get_largest_free_block[\s\S]*send\(503,[^;]+;\s*return;[\s\S]*make_shared/);
assert.match(renderer, /snapshotWindows\(\*configManager\)[\s\S]*beginChunkedResponse[\s\S]*if \(!resp\) \{\s*request->send\(503,[^;]+;\s*return;[\s\S]*resp->addHeader/);
const ws = cpp.slice(cpp.indexOf('void WebServer::notifyClients'), cpp.indexOf('void WebServer::handleApiRequest'));
assert.match(ws, /bms\["cal_due"\] = state\.bms\.soc_error_est > 5\.0f/);
assert.match(ws, /heap_caps_get_free_size\(wsCaps\)[^;]*heap_caps_get_largest_free_block\(wsCaps\)[^;]*return;[\s\S]*DynamicJsonDocument/);
assert.match(ws, /if \(doc\.overflowed\(\)\) return;[\s\S]*!json\.reserve\(len\) \|\| serializeJson\(doc, json\) != len\) return;\s*ws\.textAll\(json\)/);
assert.match(cpp, /value\.as<int>\(\) < ADC_CAL_MIN_VALUE[\s\S]*ADC_CAL_MAX_VALUE[\s\S]*return;[\s\S]*setADCCalibration\(/);
console.log('Template and C++ source checks passed');

async function browserChecks() {
  const check = (value, message) => { if (!value) throw Error(message); };
  const reply = data => ({ok: true, json: async () => data});
  const good = {success: true, calibration: [50, 100, 101, 102, 103, 104, 255]};
  const posts = [];
  let response = () => reply(good);
  window.fetch = async (url, options = {}) => {
    if (url !== '/api/calibration') return reply({endpoints: [], presets: []});
    if (options.method === 'POST') posts.push(JSON.parse(options.body));
    return response();
  };
  check(document.documentElement.lang === CURLANG, 'initial language');
  if (CONFIG_MODE) {
    check(!cw.length && $('wz-page').offsetWidth && !document.querySelector('.ct').offsetWidth, 'wizard');
    return;
  }
  check(cw.length === 5 && $('wc').querySelectorAll('select').length === 10, 'charging windows');
  check($('calSave').disabled, 'initial save state');
  await saveCalibration();
  show('bms');
  for (const [lang, label] of [['zh', '待校准'], ['en', 'Calibration due']]) {
    applyLang(lang);
    for (const key of ['miotPairOk', 'miotUnbindOk']) {
      const expected = lang === 'zh' ? /请求已提交.*绑定状态.*广播窗口/ : /request submitted.*Binding.*BLE Window/;
      check(expected.test(L[key]), `${lang} ${key}`);
    }
    for (const e of document.querySelectorAll('summary[data-i18n],.si[data-i18n],#calRetry')) {
      check(e.textContent === LANG_DATA[lang][e.dataset.i18n], e.dataset.i18n);
    }
    for (const error of [undefined, 4.9, 5, 5.04, 5.1, 50, null, '8', 6, 5]) {
      const due = typeof error === 'number' ? error > 5 : error;
      ws.onmessage({data: JSON.stringify({bms: {soc: 74.5, cal_due: due}, power: {chip_variant: 1}})});
      const hint = $('socCalHint');
      check(hint.textContent === label && !!hint.offsetWidth === (typeof error === 'number' && error > 5), `SOC ${lang} ${error}`);
      check($('b_soc').textContent === '74.5 %' && $('b_soc_bar').style.width === '74.5%', 'SOC value');
    }
  }
  check(!$('r76').children.length && !$('r24').children.length, 'collapsed registers');
  for (const [panel, id, reg] of [['bms', 'bmsRegs', 'r76'], ['power', 'powerRegs', 'r24']]) {
    show(panel);
    $(id).open = true;
    refreshRegisters();
    check($(reg).children.length === 12, reg);
  }
  upd({power: {chip_variant: 0}});
  check($('r24').children.length === 11, 'BQ24780S');
  show('webhook');
  check(!$('whVars').children.length, 'collapsed variables');
  $('whVars').parentElement.open = true;
  whRenderVars();
  check($('whVars').children.length === WH_VARS.length, 'expanded variables');
  show('config');
  for (const tab of document.querySelectorAll('.cfg-tabs button')) {
    tab.click();
    show('status');
    show('config');
    const name = tab.dataset.tab;
    check(tab.classList.contains('active') && $('p-cfg-' + name).offsetWidth, name);
    check(($('cfgSaveBar').style.display === 'none') === ['shipping', 'calibration', 'auth'].includes(name), 'save bar ' + name);
  }
  await new Promise(resolve => setTimeout(resolve, 0));
  for (const failure of [
    () => { throw Error('offline'); }, () => ({...reply(good), ok: false}),
    () => ({ok: true, json: async () => { throw Error('bad json'); }}),
    () => reply({...good, success: false}), () => reply(null), () => reply({success: true, calibration: [100]}),
    ...[49, 256, 99.5, '100', null].map(v => () => reply({success: true, calibration: [...good.calibration.slice(0, 6), v]}))
  ]) {
    response = failure;
    await loadCalibration();
    check($('calSave').disabled && !$('calRetry').hidden && !$('calContainer').childElementCount, 'invalid load');
    await saveCalibration();
  }
  let resolveLoad;
  response = () => new Promise(resolve => { resolveLoad = resolve; });
  const loading = loadCalibration();
  check($('calSave').disabled, 'pending GET');
  await saveCalibration();
  resolveLoad(reply(good));
  await loading;
  check(!$('calSave').disabled && $('calRetry').hidden && $('cal_6').value === '255', 'retry');
  $('cal_6').remove();
  await saveCalibration();
  check(!posts.length && $('calSave').disabled, 'missing control');
  response = () => reply(good);
  await loadCalibration();
  $('cal_0').value = '51';
  response = () => reply({success: false});
  const saving = saveCalibration();
  check($('calSave').disabled, 'pending POST');
  await saveCalibration();
  await saving;
  check(posts.length === 1 && !$('calSave').disabled && $('calStatus').textContent === 'Save failed', 'failed POST');
  response = () => reply({success: true});
  await saveCalibration();
  check(posts.length === 2 && posts[1].calibration.join() === '51,100,101,102,103,104,255' && $('calStatus').textContent === L.jsCalSaved, 'valid POST');
  for (const panel of ['status', 'bms', 'power', 'config', 'ota']) {
    show(panel);
    const c = document.querySelector('.ct');
    check(c.scrollWidth <= c.clientWidth + 1, 'overflow ' + panel);
  }
}

const chrome = process.env.CHROME_PATH || (process.platform === 'win32' ? 'C:/Program Files/Google/Chrome/Application/chrome.exe' : 'chromium');
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'ups-spa-'));
try {
  for (const [width, lang, mode] of [[360, 'zh', 0], [1280, 'en', 0], [390, 'en', 1]]) {
    const windows = Array.from({length: 5}, (_, id) => ({id, day_mask: 127, start_hour: id, end_hour: 23}));
    const values = {...blocks, SPA_JS: blocks.SPA_PAGE_JS, CONFIG_MODE: mode, CURLANG: lang, INITIAL_CELLS: mode ? 3 : 5,
      WSTOKEN: 'a'.repeat(32), WINDOWS: mode ? '' : JSON.stringify(windows).slice(1, -1)};
    const mock = `<script>var errors=[];window.onerror=m=>errors.push(m);window.WebSocket=class{};window.fetch=async()=>({ok:true,json:async()=>({})});</script>`;
    const runner = `<script>window.addEventListener('DOMContentLoaded',async()=>{
      try{await (${browserChecks.toString()})();if(errors.length)throw Error(errors.join(','));document.body.textContent='PASS'}
      catch(e){document.body.textContent=e.stack}
    });</script>`;
    const html = page.replace(placeholder, (_, key) => values[key] ?? '').replace('<head>', '<head>' + mock).replace('</body>', () => runner + '</body>');
    const file = path.join(tmp, 'page.html');
    fs.writeFileSync(file, html);
    const dom = execFileSync(chrome, ['--headless', '--disable-gpu', '--no-first-run', '--disable-background-networking',
      '--user-data-dir=' + path.join(tmp, 'profile'), '--window-size=' + width + ',850', '--virtual-time-budget=1000',
      '--dump-dom', pathToFileURL(file).href], {encoding: 'utf8', timeout: 20000, stdio: ['ignore', 'pipe', 'pipe']});
    const body = dom.split('<body>')[1]?.split('</body>')[0];
    assert.equal(body?.slice(0, 600), 'PASS', `${width} ${lang} mode=${mode}: ${body?.slice(0, 600)}`);
    console.log(`PASS ${width}px ${lang} mode=${mode}`);
  }
} finally {
  fs.rmSync(tmp, {recursive: true, force: true, maxRetries: 3});
}
