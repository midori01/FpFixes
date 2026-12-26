"use strict";

const STRINGS = {
  en: {
    subtitle: "Each switch clears one finding in a detector",
    saved: "Saved. Close and reopen the detector",
    compile: "Compile now",
    compiling: "Compiling…",
    compiled: "Compiled",
    needed: "Not compiled yet",
    missing: "App not installed",
    failed: "Compiling failed",
    locked: (ghz) => `Locked at ${ghz} GHz now`,
    unlocked: "Not locked now",
    no_soter: "Not needed on this phone",
    mount_ids: ["Mount ID gaps", "Gives the detector a mount list without gaps. The gaps come from other apps that have exited."],
    isolated_writes: ["Write count", "LSPosed writes a few bytes in normal apps but not in isolated processes. This makes the two equal."],
    soter_sign: ["Fingerprint payment key", "Samsung signs without a prompt after a fingerprint unlock. This refuses such requests from the detector only."],
    cpu_lock: ["Steady CPU frequency", "Keeps all CPU clusters at a steady speed while the detector is open, so its timing checks are not disturbed."],
    full_compile: ["App image", "Compiles the detector fully. Android's app image makes unused methods look redirected."],
    status_preempt: ["SELinux status contention", "Brief real-time ticks on CPU 0 while Luna is open keep its two threads colliding on the kernel lock instead of slipping past each other."],
  },
  ja: {
    subtitle: "スイッチごとに検出アプリの項目を 1 つ解消します",
    saved: "保存しました。検出アプリを開き直してください",
    compile: "今すぐコンパイル",
    compiling: "コンパイル中…",
    compiled: "コンパイル済み",
    needed: "未コンパイル",
    missing: "アプリ未インストール",
    failed: "コンパイルに失敗しました",
    locked: (ghz) => `現在 ${ghz} GHz に固定中`,
    unlocked: "現在は固定なし",
    no_soter: "この端末では不要",
    mount_ids: ["マウント ID の欠番", "欠番のないマウント一覧を検出アプリに渡します。欠番は終了した他のアプリが残したものです。"],
    isolated_writes: ["書き込み回数", "LSPosed は通常のアプリでだけ数バイト書き込みます。隔離プロセスの回数もそれに揃えます。"],
    soter_sign: ["指紋決済キー", "Samsung 端末は指紋でロックを解除した後、確認なしで署名します。検出アプリからの要求だけを拒否します。"],
    cpu_lock: ["CPU 周波数の固定", "検出アプリの表示中は全 CPU クラスターの周波数を一定に保ち、時間計測の乱れを防ぎます。"],
    full_compile: ["アプリイメージ", "検出アプリを完全にコンパイルします。アプリイメージがあると、未使用のメソッドが改変されたように見えます。"],
    status_preempt: ["SELinux status の競合維持", "Luna の表示中に CPU 0 でごく短い割り込みを入れ、2 つのスレッドがカーネルロックですれ違わず競合するようにします。"],
  },
};
const FIXES = {
  mount_ids: "Honeypot · C5",
  isolated_writes: "Honeypot · B15",
  soter_sign: "Honeypot · A11",
  cpu_lock: "Duck · Timing",
  full_compile: "Duck · Runtime",
  status_preempt: "Luna · SELinux Status",
};

const lang = navigator.language.toLowerCase().startsWith("ja") ? "ja" : "en";
const t = STRINGS[lang];
const $ = (id) => document.getElementById(id);

let calls = 0;
function ctl(...args) {
  const quoted = args.map((arg) => `'${arg.replaceAll("'", "'\\''")}'`).join(" ");
  return new Promise((resolve, reject) => {
    const name = `ctl_${++calls}`;
    window[name] = (code, stdout, stderr) => {
      delete window[name];
      if (code === 0) resolve(stdout);
      else reject(new Error(stderr.trim() || `exit ${code}`));
    };
    ksu.exec(`sh /data/adb/modules/fp_fixes/ctl.sh ${quoted}`, "{}", name);
  });
}

function parse(text) {
  return new Map(text.split("\n").filter((line) => line.includes("=")).map((line) => {
    const eq = line.indexOf("=");
    return [line.slice(0, eq), line.slice(eq + 1)];
  }));
}

function element(tag, className, text) {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text) node.textContent = text;
  return node;
}

let toastTimer;
function toast(text) {
  $("toast").textContent = text;
  $("toast").classList.add("open");
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => $("toast").classList.remove("open"), 2600);
}

let status = new Map();
let compiling = false;

function compileState() {
  const pkg = status.get("config.full_compile").slice(1).trim().split(" ")[0];
  return status.get(`compile.${pkg}`);
}

function footOf(fix) {
  const foot = element("div", "fix-foot");
  foot.append(element("span", "pill", FIXES[fix]));
  if (fix === "soter_sign" && status.get("soter") === "missing") foot.append(element("span", "pill", t.no_soter));
  if (status.get(`config.${fix}`)[0] !== "1") return foot;
  if (fix === "cpu_lock") {
    const max = status.get("cpu.max");
    const locked = max !== "0" && status.get("cpu.locked") === "1";
    foot.append(element("span", locked ? "pill ok" : "pill", locked ? t.locked((max / 1e6).toFixed(2)) : t.unlocked));
  }
  if (fix === "full_compile") {
    const state = compileState();
    const text = { done: t.compiled, needed: t.needed, missing: t.missing }[state];
    foot.append(element("span", { done: "pill ok", needed: "pill caution" }[state] || "pill", text));
    if (state === "needed") {
      const button = element("button", "btn", compiling ? t.compiling : t.compile);
      button.disabled = compiling;
      button.onclick = compile;
      foot.append(button);
    }
  }
  return foot;
}

function render() {
  $("version").textContent = status.get("version");
  $("version").hidden = false;
  $("fixes").replaceChildren(...Object.keys(FIXES).filter((fix) => status.has(`config.${fix}`)).map((fix) => {
    const [title, desc] = t[fix];
    const card = element("section", "card");
    const row = element("label", "switch-row");
    const text = element("div");
    text.append(element("h2", "", title), element("p", "desc", desc));
    const input = element("input");
    input.type = "checkbox";
    input.checked = status.get(`config.${fix}`)[0] === "1";
    input.onchange = () => toggle(fix, input.checked);
    row.append(text, input);
    card.append(row, footOf(fix));
    return card;
  }));
}

async function refresh() {
  status = parse(await ctl("status"));
  render();
}

async function toggle(fix, on) {
  const key = `config.${fix}`;
  status.set(key, (on ? "1" : "0") + status.get(key).slice(1));
  const config = [...status].filter(([name]) => name.startsWith("config."))
    .map(([name, value]) => `${name.slice(7)}=${value}`);
  try {
    await ctl("save", config.join("\n"));
    toast(t.saved);
  } catch (error) {
    toast(error.message);
  }
  await refresh();
}

async function compile() {
  compiling = true;
  render();
  try {
    if ((await ctl("compile")).includes("=failed")) toast(t.failed);
  } catch (error) {
    toast(error.message);
  }
  compiling = false;
  await refresh();
}

document.documentElement.lang = lang;
for (const node of document.querySelectorAll("[data-t]")) node.textContent = t[node.dataset.t];
document.addEventListener("visibilitychange", () => {
  if (!document.hidden && !compiling) refresh();
});
refresh().catch((error) => toast(error.message));
