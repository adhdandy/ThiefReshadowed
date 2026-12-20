// ThiefReshadowed launcher UI. The work happens in the Rust side (src/main.rs);
// this page calls its commands and shows its events.
const { invoke } = window.__TAURI__.core;
const { listen } = window.__TAURI__.event;
const $ = (id) => document.getElementById(id);

const state = { init: null, platform: "", gameOk: false, busy: false, built: false, tools: [] };
const platformInfo = () => state.init.platforms.find((p) => p.id === state.platform);

// --- Pages: 1 Game, 2 Platform, 3 Build (tools, log), 4 Play (play/deploy, mods) ---
let page = "game";
function show(name) {
  page = name;
  for (const s of document.querySelectorAll(".page")) s.hidden = s.id !== "page-" + name;
  for (const b of document.querySelectorAll("#nav button")) b.classList.toggle("current", b.dataset.page === name);
}
for (const b of document.querySelectorAll("#nav button")) b.onclick = () => show(b.dataset.page);

function setStatus(el, cls, text) {
  el.className = "status " + (cls || "");
  el.textContent = text;
}

function unlock() {
  // Play and Build need a checked game; the Build page is also where the log is.
  $("nav").querySelector('[data-page="platform"]').disabled = !state.gameOk;
  $("nav").querySelector('[data-page="build"]').disabled = !state.gameOk || !state.init.source || !platformInfo().ready;
  $("nav").querySelector('[data-page="play"]').disabled = !state.gameOk || !state.built;
  $("platform-next").disabled = state.busy || !platformInfo().ready;
  $("play-title").textContent = platformInfo().needs_java ? `Deploy: ${platformInfo().label}`
    : platformInfo().mobile ? `Install: ${platformInfo().label}` : `Play: ${platformInfo().label}`;
  $("game-next").disabled = !state.gameOk;
  $("build-title").textContent = `Build: ${platformInfo().label}`;
  const blocked = state.tools.some((t) => t.state === "install");
  $("build").disabled = state.busy || !state.gameOk || blocked;
  $("build").textContent = state.built ? "Rebuild" : "Build";
  $("cancel").hidden = !state.busy;
  for (const b of document.querySelectorAll("#step-platform button, #step-platform input, #game-browse, .tools button"))
    b.disabled = state.busy;
  $("play").disabled = state.busy || !state.built;
  $("to-build").disabled = state.busy && page !== "build";
  $("to-build").textContent = state.busy ? "Building…" : "Build…";
}

// --- 1. Game folder ---------------------------------------------------------
async function checkGame(dir) {
  setStatus($("game-status"), "", "Checking T3Main.exe…");
  const r = await invoke("check_game", { dir });
  $("game-dir").value = r.game_dir;
  $("game-hash").textContent = r.sha256 ? `SHA-256 ${r.sha256} · PE timestamp ${r.timestamp}` : "";
  const cls = { ok: "ok", unverified: "warn" }[r.status] || "bad";
  setStatus($("game-status"), cls, (r.status === "ok" ? "✓ " : r.status === "unverified" ? "⚠ " : "✗ ") + r.message);
  state.gameOk = r.status === "ok" || r.status === "unverified";
  unlock();
}

$("game-browse").onclick = async () => {
  const dir = await invoke("pick_folder", { start: $("game-dir").value || null });
  if (dir) {
    await checkGame(dir);
    if (state.gameOk) show(next());
  }
};
// Past the game folder: Play when the chosen platform is built, else Platform.
const next = () => (state.built ? "play" : "platform");
$("game-next").onclick = () => show(next());
$("platform-next").onclick = () => show(state.built ? "play" : "build");

// --- 2. Platform --------------------------------------------------------------
function renderPlatforms() {
  const box = $("platforms");
  box.innerHTML = "";
  for (const p of state.init.platforms) {
    const label = document.createElement("label");
    label.className = "platform" + (p.id === state.platform ? " selected" : "");
    label.innerHTML = `<input type="radio" name="platform" value="${p.id}">
      <div class="title"></div><div class="note"></div>`;
    label.querySelector(".title").textContent = p.label;
    label.querySelector(".title").insertAdjacentHTML("beforeend",
      `<span class="tag">${p.mobile ? "mobile" : "desktop"}</span>` + (p.ready ? "" : '<span class="tag">planned</span>'));
    label.querySelector(".note").textContent = p.note;
    label.querySelector("input").checked = p.id === state.platform;
    label.querySelector("input").onchange = () => selectPlatform(p.id);
    box.appendChild(label);
  }
}

async function selectPlatform(id) {
  state.platform = id;
  renderPlatforms();
  $("output-dir").value = platformInfo().output;
  await savePlatform();
}

async function savePlatform() {
  const p = platformInfo();
  p.output = $("output-dir").value.trim() || p.default_output;
  $("output-dir").value = p.output;
  await invoke("set_platform", { platform: p.id, output: p.output });
  await Promise.all([refreshTools(), refreshBuild()]);
}

$("output-dir").onchange = savePlatform;
$("output-browse").onclick = async () => {
  const dir = await invoke("pick_folder", { start: $("output-dir").value || state.init.home });
  if (dir) {
    $("output-dir").value = dir;
    await savePlatform();
  }
};
$("output-reset").onclick = async () => {
  $("output-dir").value = platformInfo().default_output;
  await savePlatform();
};

// --- 3. Build -------------------------------------------------------------------
const ICONS = { ok: "✓", fetch: "↓", install: "✗" };

async function refreshTools() {
  if (!state.init.source) return;
  const list = $("tools");
  try {
    state.tools = await invoke("survey_tools", { platform: state.platform });
  } catch (e) {
    state.tools = [];
    list.textContent = String(e);
  }
  list.innerHTML = "";
  for (const t of state.tools) {
    const li = document.createElement("li");
    li.className = t.state;
    li.innerHTML = `<span class="icon"></span><span class="name"></span><span class="detail"></span><span></span>`;
    li.querySelector(".icon").textContent = ICONS[t.state];
    li.querySelector(".name").textContent = t.name;
    li.querySelector(".detail").textContent = t.detail;
    li.querySelector(".detail").title = t.detail;
    if (t.state === "install") {
      const b = document.createElement("button");
      b.textContent = "Install";
      b.onclick = () => installCompiler(t.id, t.name);
      li.lastElementChild.appendChild(b);
    }
    list.appendChild(li);
  }
  unlock();
}

const logEl = $("log");
let logLines = 0;
function appendLog(line) {
  const atBottom = logEl.scrollTop + logEl.clientHeight >= logEl.scrollHeight - 4;
  logEl.appendChild(document.createTextNode(line + "\n"));
  if (++logLines > 4000) {
    logEl.removeChild(logEl.firstChild);
    logLines--;
  }
  if (atBottom) logEl.scrollTop = logEl.scrollHeight;
  const m = /^\[(\d+)\/(\d+)\]/.exec(line);
  if (m) {
    $("progress").hidden = false;
    $("progress-bar").style.width = (100 * +m[1] / +m[2]).toFixed(1) + "%";
    $("stage").textContent = `Compiling ${m[1]} / ${m[2]}`;
  }
}

function startBusy(stage) {
  state.busy = true;
  logEl.textContent = "";
  logLines = 0;
  $("progress").hidden = true;
  $("progress-bar").style.width = "0";
  $("stage").textContent = stage;
  unlock();
}

$("build").onclick = async () => {
  startBusy("Starting…");
  try {
    await invoke("start_build", { platform: state.platform });
  } catch (e) {
    appendLog(String(e));
    finish({ ok: false, message: String(e) });
  }
};
$("cancel").onclick = () => invoke("cancel");

async function installCompiler(tool, name) {
  startBusy(`Installing ${name}…`);
  try {
    await invoke("install_compiler", { tool });
  } catch (e) {
    finish({ ok: false, message: String(e) });
  }
}

async function finish(f) {
  state.busy = false;
  $("stage").textContent = f.ok ? "Done" : f.message;
  await Promise.all([refreshTools(), refreshBuild()]);
  if (f.ok) $("progress-bar").style.width = "100%";
  return f;
}

listen("log", (e) => appendLog(e.payload));
listen("stage", (e) => {
  $("stage").textContent = { tools: "Fetching tools…", build: "Building (build.py)…", copy: "Copying files…" }[e.payload] || e.payload;
});
listen("build-finished", async (e) => {
  // A good build goes back to Play; a failed one stays on the log.
  if ((await finish(e.payload)).ok && page === "build") show("play");
});
listen("install-finished", (e) => finish(e.payload));
listen("deploy-finished", async (e) => {
  devices.result = e.payload;
  await finish(e.payload);
});

// --- 4. Play -----------------------------------------------------------------------
async function refreshBuild() {
  const s = await invoke("build_status", { platform: state.platform });
  const p = platformInfo();
  state.built = s.built;
  if (s.built) {
    const when = s.built_at ? new Date(+s.built_at * 1000).toLocaleString() : "";
    setStatus($("play-status"), "ok", `✓ ${p.label} build in ${s.output}` + (when ? ` (${when})` : ""));
  } else {
    setStatus($("play-status"), "", `No ${p.label} build in ${s.output} yet.`);
  }
  $("play").hidden = !s.can_play || !s.built;
  $("to-build").hidden = s.built;
  $("rebuild").hidden = !s.built;
  $("open-output").hidden = !s.built;
  $("devices").hidden = !p.needs_java || !p.ready;  // Android's adb
  $("ios-note").hidden = !p.needs_xcode || !s.built;
  $("open-output").disabled = !s.built;
  unlock();
  await Promise.all([refreshMods(), refreshDevices()]);
}

$("play").onclick = async () => {
  try {
    await invoke("play", { platform: state.platform });
    setStatus($("play-status"), "ok", "Started ThiefReshadowed.");
  } catch (e) {
    setStatus($("play-status"), "bad", String(e));
  }
};

// --- Android devices (adb) ------------------------------------------------------
const devices = { adb: null, list: [], result: null };

function renderDevices() {
  const sel = $("device");
  const keep = sel.value;
  sel.innerHTML = "";
  for (const d of devices.list) {
    const o = document.createElement("option");
    o.value = d.serial;
    o.textContent = `${d.model || d.serial} (${d.serial})` + (d.state === "device" ? "" : ` — ${d.state}`);
    sel.appendChild(o);
  }
  const ready = devices.list.filter((d) => d.state === "device");
  if (devices.list.some((d) => d.serial === keep)) sel.value = keep;
  else if (ready.length) sel.value = ready[0].serial;
  sel.hidden = !devices.list.length;
  const chosen = devices.list.find((d) => d.serial === sel.value);
  let msg;
  const r = devices.result;
  if (state.busy) msg = `${$("stage").textContent} The output is on the Build page.`;
  else if (r) msg = r.ok ? `✓ ${r.message}` : `✗ ${r.message} (the log is on the Build page)`;
  else if (!devices.adb) msg = "adb was not found. Get adb downloads Google's platform-tools (about 10 MB) into the build's toolchains.";
  else if (devices.error) msg = `adb: ${devices.error}`;
  else if (!devices.list.length) msg = "No device: connect one by USB with USB debugging on (Developer options).";
  else if (chosen && chosen.state === "unauthorized") msg = "Accept the \"Allow USB debugging?\" prompt on the device.";
  else if (chosen && chosen.state !== "device") msg = `The device is ${chosen.state}: reconnect it.`;
  else if (!state.built) msg = "Device ready. Build first, then deploy.";
  else msg = "Deploy installs the APKs on the device (about 2.7 GB the first time) and starts the app.";
  $("device-status").textContent = msg;
  $("get-adb").hidden = !!devices.adb;
  $("deploy").hidden = !devices.adb;
  $("deploy").disabled = state.busy || !state.built || !chosen || chosen.state !== "device";
}

async function refreshDevices() {
  if (!state.init || !platformInfo().needs_java || !platformInfo().ready || document.hidden) return;
  const r = await invoke("list_devices");
  devices.adb = r.adb;
  devices.list = r.devices;
  devices.error = r.error;
  renderDevices();
}
setInterval(refreshDevices, 3000);
$("device").onchange = () => {
  devices.result = null;
  renderDevices();
};

$("deploy").onclick = async () => {
  devices.result = null;
  startBusy("Deploying to the device…");
  renderDevices();
  try {
    await invoke("deploy", { platform: state.platform, serial: $("device").value });
  } catch (e) {
    appendLog(String(e));
    finish({ ok: false, message: String(e) });
  }
};
$("get-adb").onclick = async () => {
  startBusy("Getting adb…");
  try {
    await invoke("get_adb");
  } catch (e) {
    appendLog(String(e));
    finish({ ok: false, message: String(e) });
  }
};
listen("adb-finished", async (e) => {
  await finish(e.payload);
  await refreshDevices();
});
$("to-build").onclick = $("rebuild").onclick = () => show("build");
$("open-output").onclick = () => invoke("open_folder", { path: platformInfo().output });

// Mods: what the game will load, found as src/hle/mods.cpp finds them.
let modsDir = "";
async function refreshMods() {
  const p = platformInfo();
  const box = $("mods");
  box.hidden = !p.ready;
  if (box.hidden) return;
  let m;
  try {
    m = await invoke("list_mods", { platform: p.id });
  } catch (e) {
    $("mods-notice").textContent = String(e);
    return;
  }
  modsDir = m.dir;
  const notice = $("mods-notice");
  notice.innerHTML = "";
  const code = document.createElement("code");
  code.textContent = m.dir;
  if (p.mobile) {
    notice.append("Anything in ", code, ` is packed into the ${p.needs_java ? "APKs" : "app"} when you build (rebuild after changing it). Mods found:`);
  } else {
    notice.append("Anything in the Mods folder (", code,
      ") is loaded by the game: drop a mod's folder in and it applies the next time you start. Mods found, in load order (the last wins):");
  }
  const list = $("mods-list");
  list.innerHTML = "";
  for (const name of m.mods) {
    const li = document.createElement("li");
    li.textContent = name;
    list.appendChild(li);
  }
  if (!m.mods.length) {
    const li = document.createElement("li");
    li.className = "none";
    li.textContent = m.exists ? "None (a mod is a folder with Content or System inside)." : "None yet: the folder is made by the build.";
    list.appendChild(li);
  }
  $("open-mods").disabled = !m.exists;
}
$("open-mods").onclick = () => modsDir && invoke("open_folder", { path: modsDir });
// Mods may have been copied in while the launcher was in the background.
window.addEventListener("focus", () => state.init && refreshMods());

// --- Start -------------------------------------------------------------------------
(async () => {
  state.init = await invoke("init");
  state.platform = state.init.platform;
  $("source").textContent = state.init.source
    ? `Source: ${state.init.source}`
    : state.init.source_problem || "The ThiefReshadowed source tree (build.py) was not found: run the launcher from inside the repository, or set T3R_SOURCE_DIR.";
  renderPlatforms();
  $("output-dir").value = platformInfo().output;
  unlock();
  if (state.init.game_dir) await checkGame(state.init.game_dir);
  await Promise.all([refreshTools(), refreshBuild()]);
  // Straight on when the saved game folder still checks out: to Play if built.
  show(state.gameOk ? next() : "game");
})();
