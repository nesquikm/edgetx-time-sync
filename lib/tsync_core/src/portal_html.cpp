#include "portal_html.h"

#include <stdio.h>
#include <string.h>

namespace tsync {

const char kFirstSetupFieldsHtml[] =
    "<p><b>First setup:</b> choose a password for this setup access point. From now on it will only open with "
    "that password (8-63 printable ASCII characters). Forgot it? Hold BOOT for 10 s on the bench (README).</p>"
    "<label for='tpa'>Setup password</label>"
    "<input id='tpa' name='tpa' type='password' minlength='8' maxlength='63' autocomplete='new-password'><br/>"
    "<label for='tpb'>Setup password again</label>"
    "<input id='tpb' name='tpb' type='password' minlength='8' maxlength='63' autocomplete='new-password'><br/>";

std::string htmlEscape(const char* s, size_t len) {
  std::string out;
  if (s == nullptr) return out;
  out.reserve(len + 16);
  for (size_t i = 0; i < len; ++i) {
    switch (s[i]) {
      case '&':
        out += "&amp;";
        break;
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      case '"':
        out += "&quot;";
        break;
      case '\'':
        out += "&#39;";
        break;
      case '\0':
        break;
      default:
        out += s[i];
    }
  }
  return out;
}

std::string htmlEscape(const char* s) { return htmlEscape(s, s != nullptr ? strlen(s) : 0); }

std::string hexEncode(const char* s, size_t len) {
  static const char kDigits[] = "0123456789abcdef";
  std::string out;
  if (s == nullptr) return out;
  out.reserve(2 * len);
  for (size_t i = 0; i < len; ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    out += kDigits[c >> 4];
    out += kDigits[c & 0x0F];
  }
  return out;
}

namespace {

int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

}  // namespace

bool decodeSsidHex(const char* hex, size_t len, char* out, size_t cap) {
  if (out == nullptr || cap < kSsidMaxLen + 1) return false;
  out[0] = 0;
  if (hex == nullptr || len < 2 || len > 2 * kSsidMaxLen || len % 2 != 0) return false;
  const size_t n = len / 2;
  for (size_t i = 0; i < n; ++i) {
    const int hi = hexValue(hex[2 * i]);
    const int lo = hexValue(hex[2 * i + 1]);
    if (hi < 0 || lo < 0 || (hi | lo) == 0) {
      out[0] = 0;
      return false;
    }
    out[i] = static_cast<char>(hi << 4 | lo);
  }
  out[n] = 0;
  return true;
}

namespace {

bool equals(const char* s, size_t len, const char* lit) {
  return s != nullptr && len == strlen(lit) && memcmp(s, lit, len) == 0;
}

std::string number(size_t n) {
  char b[24];
  snprintf(b, sizeof b, "%u", static_cast<unsigned>(n));
  return b;
}

const char kStyle[] =
    "<style>.n{border:1px solid #ccc;border-radius:.3rem;padding:.5rem;margin:.5rem 0}"
    ".n form{display:flex;gap:.3rem}.n button{flex:1;width:auto}</style>";

const char kLockedListText[] =
    "The saved list was written by a newer firmware: it is not used, and can't be changed here until it is "
    "cleared (Forget all saved networks, the radio's TimeSync tool, or the BOOT reset).";

// A full list while the access point has no password: nothing can be added
// (first setup only adds) or forgotten (nothing is listed) here.
const char kFullFirstSetupText[] =
    "The list is full (5 networks) and this access point has no setup password yet, so nothing can be saved "
    "here. Set the setup password, or forget a network, with the radio's TimeSync tool (Lua link); or use the "
    "BOOT reset, which also erases the saved networks.";

// Every page we render ends with this: the iOS/iPadOS captive sign-in window
// has no browser Back button, so a page without it is a dead end there.
const char kBackToMenuHtml[] = "<br/><form action='/' method='get'><button>Back</button></form>";

}  // namespace

NetAction parseNetAction(const char* a, size_t alen, const char* i, size_t ilen) {
  NetAction r = {NetAction::Kind::Invalid, 0};
  NetAction::Kind k;
  if (equals(a, alen, "up")) {
    k = NetAction::Kind::Up;
  } else if (equals(a, alen, "down")) {
    k = NetAction::Kind::Down;
  } else if (equals(a, alen, "forget")) {
    k = NetAction::Kind::Forget;
  } else if (equals(a, alen, "forgetall")) {
    r.kind = NetAction::Kind::ForgetAll;
    return r;
  } else {
    return r;
  }
  if (i == nullptr || ilen < 1 || ilen > 2 || (ilen == 2 && i[0] == '0')) return r;
  size_t v = 0;
  for (size_t j = 0; j < ilen; ++j) {
    if (i[j] < '0' || i[j] > '9') return r;
    v = v * 10 + static_cast<size_t>(i[j] - '0');
  }
  r.kind = k;
  r.index = v;
  return r;
}

bool portalHostAllowed(const char* host, size_t hostLen, const char* apIp, uint16_t port) {
  if (host == nullptr || apIp == nullptr) return false;
  const size_t ipLen = strlen(apIp);
  if (ipLen == 0 || hostLen < ipLen || memcmp(host, apIp, ipLen) != 0) return false;
  if (hostLen == ipLen) return true;
  const char* p = host + ipLen;
  const size_t plen = hostLen - ipLen - 1;
  if (*p != ':' || plen < 1 || plen > 5 || p[1] == '0') return false;
  uint32_t v = 0;
  for (size_t j = 1; j <= plen; ++j) {
    if (p[j] < '0' || p[j] > '9') return false;
    v = v * 10 + static_cast<uint32_t>(p[j] - '0');
  }
  return v == port;
}

std::string renderNetworksBody(const NetworkList& list, const NetworkRef* builtIn, size_t builtInCount,
                               bool editable, bool listLocked) {
  std::string p = kStyle;
  p += "<h3>Saved networks</h3>";
  if (!editable) {
    p += "<p>" + number(list.size()) + " saved in the portal, " + number(builtInCount) +
         " built in. They can be listed and changed once this access point has a password: save a network "
         "first (Configure WiFi).</p>";
    if (listLocked) p += std::string("<p>") + kLockedListText + "</p>";
    if (list.full()) p += std::string("<p>") + kFullFirstSetupText + "</p>";
    p += kBackToMenuHtml;
    return p;
  }
  p += "<h3>Built in</h3>";
  if (builtInCount == 0) {
    p += "<p>(none)</p>";
  } else {
    p += "<p>From secrets.h, tried FIRST, in this order; they can't be changed here:</p><ol>";
    for (size_t i = 0; i < builtInCount; ++i) p += "<li>" + htmlEscape(builtIn[i].ssid) + "</li>";
    p += "</ol>";
  }
  p += "<h3>Saved in the portal</h3>";
  p += "<p>Tried top to bottom, after the built-in ones: the first one in range that works is used. A new "
       "network goes to the bottom.</p>";
  if (listLocked) {
    p += std::string("<p>") + kLockedListText + "</p>";
  } else if (list.size() == 0) {
    p += "<p>(none saved in the portal)</p>";
  }
  for (size_t i = 0; i < list.size(); ++i) {
    const std::string name = htmlEscape(list.at(i).ssid);
    p += "<div class='n'>" + number(i + 1) + ". " + name;
    p += "<form method='POST' action='";
    p += kRouteNetworks;
    p += "'><input type='hidden' name='i' value='" + number(i) + "'><input type='hidden' name='h' value='" +
         hexEncode(list.at(i).ssid, strlen(list.at(i).ssid)) + "'>";
    if (i > 0) p += "<button name='a' value='up'>Up</button>";
    if (i + 1 < list.size()) p += "<button name='a' value='down'>Down</button>";
    p += "<button name='a' value='forget' class='D'>Forget</button></form></div>";
  }
  if (list.size() > 0 || listLocked) {
    p += "<form method='POST' action='";
    p += kRouteNetworks;
    p += "'><button name='a' value='forgetall' class='D'>Forget all saved networks</button></form>";
  }
  p += kBackToMenuHtml;
  return p;
}

static_assert(TSYNC_PORTAL_MAX_NETWORKS == 5, "update kFullFirstSetupText");

const char* portalResultText(NetResult r, bool listLocked, bool firstSetup) {
  if (r == NetResult::Unavailable && listLocked) return kLockedListText;
  if (r == NetResult::ListFull && firstSetup) return kFullFirstSetupText;
  return describe(r);
}

namespace {

// 1-4 decimal digits, nothing else; -1 if not.
int32_t formNumber(const char* s, size_t len) {
  if (s == nullptr || len < 1 || len > 4) return -1;
  int32_t v = 0;
  for (size_t i = 0; i < len; ++i) {
    if (s[i] < '0' || s[i] > '9') return -1;
    v = v * 10 + (s[i] - '0');
  }
  return v;
}

std::string numberField(const char* name, const char* label, int32_t lo, int32_t hi, uint8_t value) {
  const std::string n = name;
  return "<label for='" + n + "'>" + label + " (" + number(lo) + "-" + number(hi) + ")</label><input id='" + n +
         "' name='" + n + "' type='number' min='" + number(lo) + "' max='" + number(hi) + "' value='" +
         number(value) + "' required><br/>";
}

std::string resultBody(const char* message, const char* route, const char* button) {
  std::string p = "<p>" + htmlEscape(message) + "</p>";
  p += "<form action='";
  p += route;
  p += "' method='get'><button>";
  p += button;
  p += "</button></form>";
  p += kBackToMenuHtml;
  return p;
}

}  // namespace

RetryForm parseRetryForm(const char* on, size_t onLen, const char* min, size_t minLen, const char* cap,
                         size_t capLen, LateRetry& out) {
  const bool yes = equals(on, onLen, "1");
  if (!yes && !equals(on, onLen, "0")) return RetryForm::BadOn;
  const int32_t m = formNumber(min, minLen);
  if (!lateRetryMinutesOk(m)) return RetryForm::BadMinutes;
  const int32_t c = formNumber(cap, capLen);
  if (!lateRetryCapOk(c)) return RetryForm::BadCap;
  out = LateRetry(yes, static_cast<uint8_t>(m), static_cast<uint8_t>(c));
  return RetryForm::Ok;
}

static_assert(kLateRetryMinMinutes == 5 && kLateRetryMaxMinutes == 240 && kLateRetryMinCapS == 30 &&
                  kLateRetryMaxCapS == 150,
              "update retryFormText()");

const char* retryFormText(RetryForm r) {
  switch (r) {
    case RetryForm::Ok:
      return "";
    case RetryForm::BadOn:
      return "Choose On or Off. Nothing changed.";
    case RetryForm::BadMinutes:
      return "The interval must be a whole number of minutes from 5 to 240. Nothing changed.";
    case RetryForm::BadCap:
      return "The hard cap must be a whole number of seconds from 30 to 150. Nothing changed.";
  }
  return "";
}

const char* retryResultText(NetResult r) {
  switch (r) {
    case NetResult::Ok:
      return "Saved. Used once the portal has closed and the ESP32 has restarted.";
    case NetResult::Unchanged:
      return "Already set like this: nothing changed.";
    default:
      return describe(r);
  }
}

std::string renderRetryBody(const LateRetry& r, bool editable) {
  std::string p = "<h3>Late retry</h3>";
  p += "<p>If the ESP32 gets no time after power-up, it gives up. With the late retry on, it then tries once more "
       "every few minutes until it has the time.</p>"
       "<p><b>A retry can switch Wi-Fi on in flight; a small telemetry loss is possible.</b> Off by default.</p>";
  if (!editable) {
    p += std::string("<p>Now: ") + (r.on ? "on" : "off") + ", every " + number(r.minutes) + " minutes, at most " +
         number(r.capS) + " seconds each. It can be changed once this access point has a password: save a network "
         "first (Configure WiFi).</p>";
    p += kBackToMenuHtml;
    return p;
  }
  p += "<form method='POST' action='";
  p += kRouteRetry;
  p += "'><label for='on'>Late retry</label><select id='on' name='on'>";
  p += std::string("<option value='0'") + (r.on ? "" : " selected") + ">Off</option>";
  p += std::string("<option value='1'") + (r.on ? " selected" : "") + ">On</option></select><br/>";
  p += numberField("min", "Try again every, minutes", kLateRetryMinMinutes, kLateRetryMaxMinutes, r.minutes);
  p += numberField("cap", "Hard cap: Wi-Fi off after, seconds", kLateRetryMinCapS, kLateRetryMaxCapS, r.capS);
  p += "<p>A Wi-Fi scan still running at the cap can take up to ~10 s more.</p><button>Save</button></form>";
  p += kBackToMenuHtml;
  return p;
}

std::string renderRetryResultBody(const char* message) { return resultBody(message, kRouteRetry, "Late retry"); }

std::string renderResultBody(const char* message) { return resultBody(message, kRouteNetworks, "Saved networks"); }

std::string renderJoiningBody(const char* ssid) {
  return "<p>Trying to join <b>" + htmlEscape(ssid) +
         "</b> (up to 20 s). If that works, it is saved and the ESP32 restarts: this access point disappears. If "
         "not, nothing is saved and the access point comes back: reconnect to it and try again.</p>" +
         kBackToMenuHtml;
}

}  // namespace tsync
