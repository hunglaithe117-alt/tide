// Tide RSS Clipper — MV3 background service worker.
// Keeps per-tab discovered feeds in session storage and updates the toolbar badge.
"use strict";

const STORAGE_PREFIX = "tabFeeds:";

function tabKey(tabId) {
  return `${STORAGE_PREFIX}${tabId}`;
}

async function updateBadge(tabId, count) {
  try {
    if (count > 0) {
      await chrome.action.setBadgeText({ tabId, text: count > 9 ? "9+" : String(count) });
      await chrome.action.setBadgeBackgroundColor({ tabId, color: "#0d9488" });
      await chrome.action.setBadgeTextColor({ tabId, color: "#ffffff" });
      await chrome.action.setTitle({
        tabId,
        title: `Tide: ${count} feed${count === 1 ? "" : "s"} found on this page`,
      });
    } else {
      await chrome.action.setBadgeText({ tabId, text: "" });
      await chrome.action.setTitle({ tabId, title: "Add feeds to Tide" });
    }
  } catch {
    // Tab may have closed before badge update completed.
  }
}

chrome.runtime.onMessage.addListener((msg, sender, sendResponse) => {
  if (!msg) return false;

  if (msg.type === "TIDE_FEEDS_DETECTED" && sender.tab && typeof sender.tab.id === "number") {
    const tabId = sender.tab.id;
    const feeds = Array.isArray(msg.feeds) ? msg.feeds : [];
    const payload = {
      pageUrl: msg.pageUrl || sender.tab.url || "",
      pageTitle: msg.pageTitle || sender.tab.title || "",
      feeds,
      updatedAt: Date.now(),
    };
    chrome.storage.session
      .set({ [tabKey(tabId)]: payload })
      .then(() => updateBadge(tabId, feeds.length))
      .then(() => sendResponse({ ok: true }))
      .catch(() => sendResponse({ ok: false }));
    return true;
  }

  if (msg.type === "TIDE_GET_TAB_FEEDS" && typeof msg.tabId === "number") {
    chrome.storage.session
      .get(tabKey(msg.tabId))
      .then((res) => sendResponse(res[tabKey(msg.tabId)] || { feeds: [] }))
      .catch(() => sendResponse({ feeds: [] }));
    return true;
  }

  return false;
});

chrome.tabs.onUpdated.addListener((tabId, changeInfo) => {
  if (typeof changeInfo.url === "string") {
    chrome.storage.session.remove(tabKey(tabId)).catch(() => {});
    updateBadge(tabId, 0);
  }
});

chrome.tabs.onRemoved.addListener((tabId) => {
  chrome.storage.session.remove(tabKey(tabId)).catch(() => {});
});
