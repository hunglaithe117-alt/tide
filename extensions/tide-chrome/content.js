// Tide RSS Clipper — content script.
// Automatically scans the active page for RSS, Atom, JSON Feed, YouTube, Reddit, and GitHub feeds.
(() => {
  "use strict";

  // Guard against double injection in the same isolated world (e.g. on-demand scripting fallback).
  if (globalThis.__tideRssClipperInjected) return;

  const FEED_TYPES = {
    "application/rss+xml": "RSS",
    "application/atom+xml": "Atom",
    "application/rdf+xml": "RSS",
    "application/feed+json": "JSON",
    "application/json": "JSON",
    "text/rss+xml": "RSS",
    "text/atom+xml": "Atom",
  };

  const FEED_HREF_RE =
    /(?:\/(?:feed|rss|atom)(?:\/|$|\?)|(?:feed|rss|atom)\.(?:xml|rss|atom|json)(?:$|\?)|\.(?:rss|atom)(?:$|\?)|[?&](?:format|alt|type)=(?:rss|atom))/i;

  function toHttpUrl(raw, base = location.href) {
    if (!raw) return null;
    try {
      const u = new URL(raw.trim(), base);
      if (u.protocol !== "http:" && u.protocol !== "https:") return null;
      u.hash = "";
      return u.toString();
    } catch {
      return null;
    }
  }

  function cleanTitle(raw, fallback) {
    const t = (raw || "").replace(/\s+/g, " ").trim();
    return t || fallback;
  }

  function guessFormat(url, mime) {
    const m = (mime || "").toLowerCase().split(";")[0].trim();
    if (FEED_TYPES[m]) return FEED_TYPES[m];
    const lower = url.toLowerCase();
    if (lower.includes("youtube.com/feeds/")) return "YouTube";
    if (lower.includes("reddit.com/") && lower.endsWith(".rss")) return "Reddit";
    if (lower.includes("github.com/") && lower.endsWith(".atom")) return "GitHub";
    if (lower.includes("json")) return "JSON";
    if (lower.includes("atom")) return "Atom";
    return "RSS";
  }

  function detectDirectFeed() {
    const ct = (document.contentType || "").toLowerCase();
    const root = document.documentElement;
    const tag = root ? root.tagName.toLowerCase() : "";
    if (
      ct.includes("rss") ||
      ct.includes("atom") ||
      ct.includes("feed+json") ||
      tag === "rss" ||
      tag === "feed" ||
      tag === "rdf:rdf"
    ) {
      return {
        url: toHttpUrl(location.href),
        title: cleanTitle(
          document.querySelector("channel > title, feed > title")?.textContent,
          location.hostname
        ),
        format: tag === "feed" || ct.includes("atom") ? "Atom" : ct.includes("json") ? "JSON" : "RSS",
        source: "direct",
      };
    }

    // Chrome wraps raw text/xml and application/xml feeds in an HTML viewer container.
    const xmlSource = document.getElementById("webkit-xml-viewer-source-xml");
    if (xmlSource && xmlSource.firstElementChild) {
      const innerTag = xmlSource.firstElementChild.tagName.toLowerCase();
      if (innerTag === "rss" || innerTag === "feed" || innerTag === "rdf:rdf") {
        return {
          url: toHttpUrl(location.href),
          title: cleanTitle(
            xmlSource.querySelector("channel > title, feed > title")?.textContent,
            location.hostname
          ),
          format: innerTag === "feed" ? "Atom" : "RSS",
          source: "direct",
        };
      }
    }

    // Chrome renders raw JSON Feed responses inside a <pre> block.
    if (ct.includes("json")) {
      const pre = document.body?.firstElementChild;
      if (pre && pre.tagName === "PRE" && pre.textContent && pre.textContent.length < 2_000_000) {
        try {
          const parsed = JSON.parse(pre.textContent);
          if (
            parsed &&
            typeof parsed === "object" &&
            typeof parsed.version === "string" &&
            parsed.version.startsWith("https://jsonfeed.org/version/")
          ) {
            return {
              url: toHttpUrl(location.href),
              title: cleanTitle(parsed.title, location.hostname),
              format: "JSON",
              source: "direct",
            };
          }
        } catch {
          // Not valid JSON Feed.
        }
      }
    }
    return null;
  }

  const GITHUB_RESERVED = new Set([
    "features", "topics", "explore", "settings", "notifications",
    "marketplace", "orgs", "sponsors", "login", "signup", "search",
    "trending", "collections", "events", "about", "security", "solutions",
    "pricing", "apps", "site", "users", "enterprise", "resources",
    "customer-stories", "readme", "advisories", "codespaces", "copilot",
    "discussions", "issues", "pulls", "gist", "team", "contact",
    "trust-center", "education", "partners", "accelerators", "new",
    "watch", "stars", "dashboard", "account", "organizations",
  ]);

  function detectSmartSiteFeeds() {
    const found = [];
    const host = location.hostname.replace(/^www\./i, "").toLowerCase();
    const path = location.pathname;

    // YouTube channels and playlists (avoid stale <meta> channelId on /watch SPA nav).
    if (host === "youtube.com" || host === "m.youtube.com") {
      const playlistId = new URLSearchParams(location.search).get("list");
      if (playlistId && /^[A-Za-z0-9_-]{8,}$/.test(playlistId)) {
        found.push({
          url: `https://www.youtube.com/feeds/videos.xml?playlist_id=${encodeURIComponent(playlistId)}`,
          title: cleanTitle(document.title.replace(/\s*-\s*YouTube$/i, ""), "YouTube Playlist"),
          format: "YouTube",
          source: "site",
        });
      }
      const chMatch = path.match(/^\/channel\/(UC[A-Za-z0-9_-]{20,})/);
      let channelId = chMatch ? chMatch[1] : null;
      if (!channelId && /^\/(?:@|c\/|user\/)/.test(path)) {
        const canonical = document.querySelector('link[rel="canonical"]')?.getAttribute("href") || "";
        const canonMatch = canonical.match(/\/channel\/(UC[A-Za-z0-9_-]{20,})/);
        if (canonMatch) channelId = canonMatch[1];
        if (!channelId && document.readyState === "complete") {
          const metaCh =
            document.querySelector('meta[itemprop="identifier"]')?.getAttribute("content") ||
            document.querySelector('meta[itemprop="channelId"]')?.getAttribute("content");
          if (metaCh && /^UC[A-Za-z0-9_-]{20,}$/.test(metaCh)) channelId = metaCh;
        }
      }
      if (channelId && /^UC[A-Za-z0-9_-]{20,}$/.test(channelId)) {
        found.push({
          url: `https://www.youtube.com/feeds/videos.xml?channel_id=${encodeURIComponent(channelId)}`,
          title: cleanTitle(document.title.replace(/\s*-\s*YouTube$/i, ""), "YouTube Channel"),
          format: "YouTube",
          source: "site",
        });
      }
    }

    // Reddit subreddits (listing pages and post pages inside a subreddit)
    if (host === "reddit.com" || host === "old.reddit.com" || host === "new.reddit.com") {
      const subMatch = path.match(/^\/r\/([A-Za-z0-9_]+)(?:\/(hot|new|top|rising|best))?(?:\/|$)/i);
      if (subMatch) {
        const sub = subMatch[1];
        const sortSegment = subMatch[2] ? `/${subMatch[2].toLowerCase()}` : "";
        found.push({
          url: `https://www.reddit.com/r/${sub}${sortSegment}.rss`,
          title: `r/${sub}${subMatch[2] ? " (" + subMatch[2].toLowerCase() + ")" : ""}`,
          format: "Reddit",
          source: "site",
        });
      }
    }

    // GitHub repositories (releases + commits)
    if (host === "github.com") {
      const repoMatch = path.match(/^\/([A-Za-z0-9_.-]+)\/([A-Za-z0-9_.-]+)(?:\/.*)?$/);
      if (repoMatch && !GITHUB_RESERVED.has(repoMatch[1].toLowerCase())) {
        const owner = repoMatch[1];
        const repo = repoMatch[2].replace(/\.git$/i, "");
        if (repo && repo !== "." && repo !== "..") {
          found.push({
            url: `https://github.com/${owner}/${repo}/releases.atom`,
            title: `${owner}/${repo} — Releases`,
            format: "GitHub",
            source: "site",
          });
          found.push({
            url: `https://github.com/${owner}/${repo}/commits.atom`,
            title: `${owner}/${repo} — Commits`,
            format: "GitHub",
            source: "site",
          });
        }
      }
    }

    return found;
  }

  function scanPage() {
    const byUrl = new Map();
    const pageTitle = cleanTitle(document.title, location.hostname);

    const add = (entry) => {
      if (!entry || !entry.url) return;
      const key = entry.url.replace(/\/+$/, "").toLowerCase();
      if (byUrl.has(key)) return;
      byUrl.set(key, {
        url: entry.url,
        title: cleanTitle(entry.title, pageTitle),
        format: entry.format || guessFormat(entry.url, entry.mime),
        source: entry.source || "link",
      });
    };

    // 1. Direct feed page
    add(detectDirectFeed());

    // 2. Standard <link rel="alternate"> autodiscovery
    const links = document.querySelectorAll('link[rel~="alternate"][href]');
    for (const el of links) {
      const type = (el.getAttribute("type") || "").toLowerCase().split(";")[0].trim();
      const href = el.getAttribute("href");
      const url = toHttpUrl(href);
      if (!url) continue;
      if (FEED_TYPES[type]) {
        // Ignore generic JSON unless URL actually looks like a feed.
        if (type === "application/json" && !FEED_HREF_RE.test(url)) continue;
        add({
          url,
          title: el.getAttribute("title") || `${pageTitle} (${FEED_TYPES[type]})`,
          format: FEED_TYPES[type],
          mime: type,
          source: "link",
        });
      } else if ((type === "text/xml" || type === "application/xml") && FEED_HREF_RE.test(url)) {
        add({
          url,
          title: el.getAttribute("title") || pageTitle,
          mime: type,
          source: "link",
        });
      }
    }

    // 3. Smart site-specific feeds (YouTube, Reddit, GitHub)
    for (const f of detectSmartSiteFeeds()) add(f);

    // 4. Heuristic <a href> links when few/no feeds found via <link>
    if (byUrl.size < 4) {
      const anchors = document.querySelectorAll("a[href]");
      let anchorHits = 0;
      for (const a of anchors) {
        if (anchorHits >= 5 || byUrl.size >= 12) break;
        const rawHref = a.getAttribute("href");
        if (!rawHref || rawHref.startsWith("#") || rawHref.startsWith("javascript:")) continue;
        const url = toHttpUrl(rawHref);
        if (!url) continue;
        try {
          const parsed = new URL(url);
          if (parsed.hostname !== location.hostname) continue;
          if (!FEED_HREF_RE.test(parsed.pathname + parsed.search)) continue;
          const label = cleanTitle(a.textContent || a.getAttribute("title"), pageTitle);
          add({
            url,
            title: label.length > 80 ? pageTitle : label,
            source: "anchor",
          });
          anchorHits++;
        } catch {
          // ignore malformed URL
        }
      }
    }

    return Array.from(byUrl.values()).slice(0, 20);
  }

  function report(feeds) {
    if (!chrome.runtime || !chrome.runtime.id) return;
    try {
      const maybePromise = chrome.runtime.sendMessage({
        type: "TIDE_FEEDS_DETECTED",
        pageUrl: location.href,
        pageTitle: document.title || location.hostname,
        feeds,
      });
      if (maybePromise && typeof maybePromise.catch === "function") {
        maybePromise.catch(() => {});
      }
    } catch {
      // Extension context may have been reloaded.
    }
  }

  // Initial scan on document idle
  let lastFeeds = scanPage();
  report(lastFeeds);

  // Re-scan on SPA navigation (YouTube, GitHub, Reddit, Next.js) with debouncing.
  let lastUrl = location.href;
  let navTimer = null;
  const scheduleRescan = () => {
    if (location.href === lastUrl) return;
    lastUrl = location.href;
    if (navTimer !== null) clearTimeout(navTimer);
    navTimer = setTimeout(() => {
      navTimer = null;
      lastFeeds = scanPage();
      report(lastFeeds);
    }, 500);
  };

  window.addEventListener("popstate", scheduleRescan);
  window.addEventListener("hashchange", scheduleRescan);
  window.addEventListener("yt-navigate-finish", () => {
    lastUrl = location.href;
    if (navTimer !== null) clearTimeout(navTimer);
    navTimer = setTimeout(() => {
      navTimer = null;
      lastFeeds = scanPage();
      report(lastFeeds);
    }, 200);
  });

  // Fallback for pushState/replaceState SPAs without hammering on every mutation.
  let lastCheckMs = 0;
  const observer = new MutationObserver(() => {
    const now = Date.now();
    if (now - lastCheckMs < 250) return;
    lastCheckMs = now;
    scheduleRescan();
  });
  if (document.documentElement) {
    observer.observe(document.documentElement, { childList: true, subtree: true });
  }

  chrome.runtime.onMessage.addListener((msg, _sender, sendResponse) => {
    if (msg && msg.type === "TIDE_SCAN_NOW") {
      lastFeeds = scanPage();
      report(lastFeeds);
      sendResponse({
        pageUrl: location.href,
        pageTitle: document.title || location.hostname,
        feeds: lastFeeds,
      });
    }
  });
  globalThis.__tideRssClipperInjected = true;
})();
