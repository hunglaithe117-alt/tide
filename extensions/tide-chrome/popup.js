// Tide RSS Clipper — popup controller.
// Uses one-shot chrome.runtime.sendNativeMessage() calls so Tide's SQLite lock is never held open.
"use strict";

const NATIVE_HOST = "app.tide.reader";

const state = {
  connected: false,
  mode: "offline",
  pageUrl: "",
  feeds: [],
  subscribedMap: new Map(), // normalized url -> { feedId, title }
  tabId: null,
};

const el = {
  statusPill: document.getElementById("statusPill"),
  statsLine: document.getElementById("statsLine"),
  setupBanner: document.getElementById("setupBanner"),
  folderSelect: document.getElementById("folderSelect"),
  feedList: document.getElementById("feedList"),
  rescanBtn: document.getElementById("rescanBtn"),
  addAllBtn: document.getElementById("addAllBtn"),
  manualForm: document.getElementById("manualForm"),
  manualUrl: document.getElementById("manualUrl"),
  manualAddBtn: document.getElementById("manualAddBtn"),
  toast: document.getElementById("toast"),
  openAppBtn: document.getElementById("openAppBtn"),
  extIdCode: document.getElementById("extIdCode"),
};

function sendNative(payload) {
  return new Promise((resolve, reject) => {
    try {
      chrome.runtime.sendNativeMessage(NATIVE_HOST, payload, (response) => {
        if (chrome.runtime.lastError) {
          reject(new Error(chrome.runtime.lastError.message));
          return;
        }
        resolve(response || { ok: false, error: "Empty response from Tide" });
      });
    } catch (err) {
      reject(err);
    }
  });
}

function showToast(text, kind = "ok") {
  el.toast.textContent = text;
  el.toast.className = `toast ${kind}`;
}

function normalizeUrlForDisplayCheck(raw) {
  try {
    const u = new URL(raw);
    u.hash = "";
    u.hostname = u.hostname.toLowerCase();
    return u.toString().replace(/\/+$/, "");
  } catch {
    return (raw || "").trim().toLowerCase();
  }
}

function populateFolders(folders) {
  const previous = el.folderSelect.value;
  el.folderSelect.innerHTML = "";
  const rootOpt = document.createElement("option");
  rootOpt.value = "";
  rootOpt.textContent = "No folder (top level)";
  el.folderSelect.appendChild(rootOpt);

  if (!Array.isArray(folders)) return;
  const byId = new Map(folders.map((f) => [f.id, f]));
  const labelFor = (folder) => {
    const parts = [folder.name];
    let cur = folder;
    for (let depth = 0; depth < 8 && cur && cur.parentId; depth++) {
      const parent = byId.get(cur.parentId);
      if (!parent) break;
      parts.unshift(parent.name);
      cur = parent;
    }
    return parts.join(" / ");
  };

  const entries = folders
    .map((folder) => ({ id: folder.id, label: labelFor(folder) }))
    .sort((a, b) => a.label.localeCompare(b.label));

  for (const entry of entries) {
    const opt = document.createElement("option");
    opt.value = String(entry.id);
    opt.textContent = entry.label;
    el.folderSelect.appendChild(opt);
  }
  if (previous) el.folderSelect.value = previous;
}

function setModeBadge(mode) {
  state.mode = mode === "app" ? "app" : "direct";
  if (state.mode === "app") {
    el.statusPill.textContent = "App running";
    el.statusPill.className = "pill pill-app";
  } else {
    el.statusPill.textContent = "Direct DB";
    el.statusPill.className = "pill pill-direct";
  }
}

function renderStatus(res) {
  if (res && res.ok) {
    state.connected = true;
    el.setupBanner.classList.add("hidden");
    el.folderSelect.disabled = false;
    setModeBadge(res.mode || "direct");
    const feeds = res.feedCount ?? 0;
    const unread = res.unreadCount ?? 0;
    el.statsLine.textContent = `${feeds} feeds · ${unread} unread`;
    populateFolders(res.folders);
  } else {
    state.connected = false;
    state.mode = "offline";
    el.statusPill.textContent = "Helper missing";
    el.statusPill.className = "pill pill-offline";
    el.statsLine.textContent = "Using tide:// fallback";
    el.setupBanner.classList.remove("hidden");
    el.folderSelect.disabled = true;
  }
}

function isSubscribed(url) {
  const key = normalizeUrlForDisplayCheck(url);
  return state.subscribedMap.has(key);
}

function renderFeeds() {
  el.feedList.innerHTML = "";
  if (!state.feeds.length) {
    const p = document.createElement("p");
    p.className = "empty";
    p.textContent = "No RSS/Atom feeds detected on this page. Paste a URL below.";
    el.feedList.appendChild(p);
    el.addAllBtn.classList.add("hidden");
    return;
  }

  let unsubscribedCount = 0;
  for (const feed of state.feeds) {
    const subscribed = isSubscribed(feed.url);
    if (!subscribed) unsubscribedCount++;

    const row = document.createElement("div");
    row.className = "feed-item";

    const meta = document.createElement("div");
    meta.className = "feed-meta";

    const titleRow = document.createElement("div");
    titleRow.className = "feed-title-row";

    const titleEl = document.createElement("span");
    titleEl.className = "feed-title";
    titleEl.textContent = feed.title || feed.url;
    titleEl.title = feed.title || feed.url;

    const tagEl = document.createElement("span");
    tagEl.className = "format-tag";
    tagEl.textContent = feed.format || "RSS";

    titleRow.appendChild(titleEl);
    titleRow.appendChild(tagEl);

    const urlEl = document.createElement("div");
    urlEl.className = "feed-url";
    urlEl.textContent = feed.url;
    urlEl.title = feed.url;

    meta.appendChild(titleRow);
    meta.appendChild(urlEl);

    const btn = document.createElement("button");
    btn.type = "button";
    if (subscribed) {
      btn.className = "btn-added";
      btn.textContent = "Added";
      btn.disabled = true;
    } else {
      btn.className = "btn-primary";
      btn.textContent = state.connected ? "Add" : "Open";
      btn.addEventListener("click", () => addSingleFeed(feed, btn));
    }

    row.appendChild(meta);
    row.appendChild(btn);
    el.feedList.appendChild(row);
  }

  if (state.connected && unsubscribedCount >= 2) {
    el.addAllBtn.textContent = `Add all (${unsubscribedCount})`;
    el.addAllBtn.classList.remove("hidden");
  } else {
    el.addAllBtn.classList.add("hidden");
  }
}

async function refreshSubscribedCheck() {
  if (!state.connected || !state.feeds.length) return;
  try {
    const res = await sendNative({
      action: "check_urls",
      urls: state.feeds.map((f) => f.url),
    });
    if (res && res.ok && Array.isArray(res.results)) {
      for (const item of res.results) {
        if (item.subscribed) {
          const info = {
            feedId: item.feedId,
            title: item.title,
            canonicalKey: item.canonicalKey || "",
          };
          state.subscribedMap.set(normalizeUrlForDisplayCheck(item.url), info);
          if (item.canonicalKey) {
            state.subscribedMap.set(normalizeUrlForDisplayCheck(item.canonicalKey), info);
          }
        }
      }
    }
  } catch {
    // Non-fatal
  }
}

async function addSingleFeed(feed, buttonEl, { silent = false } = {}) {
  if (!state.connected) {
    let parsed;
    try {
      parsed = new URL(feed.url);
    } catch {
      if (!silent) showToast("Please enter a valid http(s) URL.", "error");
      return { ok: false, error: "invalid_url" };
    }
    if (parsed.protocol !== "http:" && parsed.protocol !== "https:") {
      if (!silent) showToast("Only http and https feed URLs are allowed.", "error");
      return { ok: false, error: "invalid_url" };
    }
    const deepLink = `tide://subscribe?url=${encodeURIComponent(parsed.toString())}`;
    chrome.tabs.create({ url: deepLink });
    if (!silent) showToast("Opened Tide via tide:// link.", "ok");
    return { ok: true, existed: false };
  }

  const prevLabel = buttonEl ? buttonEl.textContent : "";
  if (buttonEl) {
    buttonEl.disabled = true;
    buttonEl.textContent = "Adding…";
  }

  const payload = {
    action: "add_feed",
    url: feed.url,
    title: feed.title || "",
    siteUrl: state.pageUrl || "",
  };
  const folderId = Number(el.folderSelect.value);
  if (Number.isInteger(folderId) && folderId > 0) {
    payload.folderId = folderId;
  }

  try {
    const res = await sendNative(payload);
    if (!res || !res.ok) {
      throw new Error((res && res.error) || "Failed to add feed");
    }
    if (res.mode && res.mode !== state.mode) {
      setModeBadge(res.mode);
    }
    const info = {
      feedId: res.feedId,
      title: res.title || feed.title,
      canonicalKey: res.canonicalKey || "",
    };
    state.subscribedMap.set(normalizeUrlForDisplayCheck(feed.url), info);
    if (res.canonicalKey) {
      state.subscribedMap.set(normalizeUrlForDisplayCheck(res.canonicalKey), info);
    }
    if (!silent) {
      showToast(
        res.existed
          ? "Already subscribed in Tide."
          : res.mode === "app"
            ? "Added to Tide and fetching now."
            : "Saved to Tide database (will fetch next launch).",
        "ok"
      );
    }
    renderFeeds();
    // Refresh count line
    const ping = await sendNative({ action: "ping" });
    if (ping && ping.ok) {
      if (ping.mode && ping.mode !== state.mode) setModeBadge(ping.mode);
      el.statsLine.textContent = `${ping.feedCount} feeds · ${ping.unreadCount} unread`;
    }
    return { ok: true, existed: Boolean(res.existed) };
  } catch (err) {
    if (buttonEl) {
      buttonEl.disabled = false;
      buttonEl.textContent = prevLabel || "Add";
    }
    if (!silent) showToast(err.message || "Error adding feed", "error");
    return { ok: false, error: err.message || "Error adding feed" };
  }
}

function isScriptableUrl(rawUrl) {
  if (!rawUrl || typeof rawUrl !== "string") return false;
  try {
    const parsed = new URL(rawUrl);
    return parsed.protocol === "http:" || parsed.protocol === "https:";
  } catch {
    return false;
  }
}

async function requestTabScan(tab) {
  try {
    const res = await chrome.tabs.sendMessage(tab.id, { type: "TIDE_SCAN_NOW" });
    if (res && Array.isArray(res.feeds)) return res;
  } catch {
    // Content script may not be injected yet (e.g., tab was open before extension install/reload).
  }

  if (!isScriptableUrl(tab.url)) return null;
  if (!chrome.scripting || typeof chrome.scripting.executeScript !== "function") return null;

  try {
    await chrome.scripting.executeScript({
      target: { tabId: tab.id },
      files: ["content.js"],
    });
    const res = await chrome.tabs.sendMessage(tab.id, { type: "TIDE_SCAN_NOW" });
    if (res && Array.isArray(res.feeds)) return res;
  } catch {
    // Restricted pages (e.g. Chrome Web Store) or closed tabs reject script injection.
  }
  return null;
}

async function scanActiveTab(forceRescan = false) {
  const [tab] = await chrome.tabs.query({ active: true, currentWindow: true });
  if (!tab || typeof tab.id !== "number") return { scannable: false };
  state.tabId = tab.id;
  state.pageUrl = tab.url || "";

  if (forceRescan) {
    const res = await requestTabScan(tab);
    if (res) {
      state.feeds = res.feeds;
      state.pageUrl = res.pageUrl || state.pageUrl;
      return { scannable: true };
    }
    state.feeds = [];
    return { scannable: false };
  }

  const cached = await new Promise((resolve) => {
    chrome.runtime.sendMessage({ type: "TIDE_GET_TAB_FEEDS", tabId: tab.id }, (response) => {
      if (chrome.runtime.lastError) {
        resolve({ feeds: [] });
        return;
      }
      resolve(response || { feeds: [] });
    });
  });
  const cacheMatchesTab =
    cached &&
    Array.isArray(cached.feeds) &&
    cached.feeds.length > 0 &&
    typeof cached.pageUrl === "string" &&
    cached.pageUrl.length > 0 &&
    cached.pageUrl === state.pageUrl;
  if (cacheMatchesTab) {
    state.feeds = cached.feeds;
    state.pageUrl = cached.pageUrl;
    return { scannable: true };
  }

  // Ask content script once (injecting on demand for already-open http/https tabs).
  const res = await requestTabScan(tab);
  if (res) {
    state.feeds = res.feeds;
    state.pageUrl = res.pageUrl || state.pageUrl;
    return { scannable: true };
  }
  state.feeds = [];
  return { scannable: false };
}

async function init() {
  el.extIdCode.textContent = chrome.runtime.id;

  const statusPromise = sendNative({ action: "status" }).catch(() => ({ ok: false }));
  const scanPromise = scanActiveTab(false);

  const [statusRes] = await Promise.all([statusPromise, scanPromise]);
  renderStatus(statusRes);
  await refreshSubscribedCheck();
  renderFeeds();
}

el.rescanBtn.addEventListener("click", async () => {
  el.rescanBtn.disabled = true;
  const result = await scanActiveTab(true);
  await refreshSubscribedCheck();
  renderFeeds();
  el.rescanBtn.disabled = false;
  if (result && !result.scannable) {
    showToast("This page cannot be scanned by Chrome extensions.", "error");
  } else {
    showToast(`Scanned page (${state.feeds.length} found).`, "ok");
  }
});

el.addAllBtn.addEventListener("click", async () => {
  el.addAllBtn.disabled = true;
  const pending = state.feeds.filter((f) => !isSubscribed(f.url));
  let added = 0;
  let existed = 0;
  let failed = 0;
  let lastErr = "";
  for (const feed of pending) {
    const res = await addSingleFeed(feed, null, { silent: true });
    if (res.ok) {
      if (res.existed) existed++;
      else added++;
    } else {
      failed++;
      lastErr = res.error || "failed";
    }
  }
  el.addAllBtn.disabled = false;
  if (failed > 0) {
    showToast(`Added ${added}, already had ${existed}, ${failed} failed (${lastErr}).`, "error");
  } else if (added > 0) {
    showToast(`Added ${added} feed${added === 1 ? "" : "s"}${existed ? ` (${existed} existed)` : ""}.`, "ok");
  } else {
    showToast("All detected feeds are already subscribed.", "ok");
  }
});

el.manualForm.addEventListener("submit", async (e) => {
  e.preventDefault();
  const url = el.manualUrl.value.trim();
  if (!url) return;
  let parsed;
  try {
    parsed = new URL(url);
  } catch {
    showToast("Please enter a valid http:// or https:// URL.", "error");
    return;
  }
  if (parsed.protocol !== "http:" && parsed.protocol !== "https:") {
    showToast("Only http:// and https:// feed URLs are allowed.", "error");
    return;
  }
  el.manualAddBtn.disabled = true;
  const res = await addSingleFeed({ url: parsed.toString(), title: "", format: "RSS" }, null);
  el.manualAddBtn.disabled = false;
  if (res.ok) {
    el.manualUrl.value = "";
  }
});

el.openAppBtn.addEventListener("click", async () => {
  if (state.connected) {
    try {
      await sendNative({ action: "open_app" });
      window.close();
      return;
    } catch {
      // Fallback below
    }
  }
  chrome.tabs.create({ url: "tide://" });
  window.close();
});

init();
