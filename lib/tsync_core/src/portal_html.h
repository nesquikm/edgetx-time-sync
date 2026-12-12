// The setup portal's own pages (the network list with Up/Down/Forget, and
// the result of a save), and the parsing of their requests. Everything an
// SSID or any other outside string goes through htmlEscape(): SSIDs may hold
// < > & " ' and anything else.
#pragma once

#include <stddef.h>
#include <string>

#include "network_manager.h"
#include "network_priority.h"

namespace tsync {

// Our routes. Never one of portal_guard's blocked routes (static_assert in
// main.cpp); "/wifisave" replaces WiFiManager's own save handler.
constexpr const char kRouteNetworks[] = "/tsync/networks";  // GET: list, POST: an action
constexpr const char kRouteSave[] = "/wifisave";

// & < > " ' become entities; NUL bytes are dropped.
std::string htmlEscape(const char* s, size_t len);
std::string htmlEscape(const char* s);

// The network page's forms carry the SSID as lowercase hex (field "h"):
// an SSID is any bytes, and one that isn't valid UTF-8 would come back from
// the browser changed (and then match no entry).
std::string hexEncode(const char* s, size_t len);
// Decodes such a field into out (NUL-terminated): an even count of hex
// digits (either case) for 1..kSsidMaxLen bytes, none of them NUL. False
// (out = "") for anything else; cap must hold kSsidMaxLen + 1.
bool decodeSsidHex(const char* hex, size_t len, char* out, size_t cap);

struct NetAction {
  enum class Kind : uint8_t { Up, Down, Forget, ForgetAll, Invalid };
  Kind kind;
  size_t index;  // for Up, Down, Forget
};

// a = "up" | "down" | "forget" | "forgetall" exactly; i = a decimal index
// without sign, spaces or leading zeros, 0..99 (ignored for forgetall).
// Anything else: Invalid. The SSID check is NetworkManager's.
NetAction parseNetAction(const char* a, size_t alen, const char* i, size_t ilen);

// True if a request's Host header names the portal itself: exactly the
// access point's IP (apIp, dotted), or that IP with ":" and the server's
// port (decimal, no leading zero). A page from any other origin (a DNS
// rebinding name, another site in the phone's browser) sends its own name,
// so its POSTs are refused. Empty or null: false.
bool portalHostAllowed(const char* host, size_t hostLen, const char* apIp, uint16_t port);

// The body of the network page. builtIn: the usable secrets.h networks in
// file order. editable = false (open first-setup access point): no buttons,
// and no network names at all, only counts. listLocked: the stored list has
// an unknown format (NetworkManager::listLocked): said so, with the Forget
// all button that clears it.
std::string renderNetworksBody(const NetworkList& list, const NetworkRef* builtIn, size_t builtInCount,
                               bool editable, bool listLocked = false);

// The portal's text for a refused save or list change: describe(r), or a
// more helpful one where the portal's situation calls for it (a list of an
// unknown format: listLocked; a full list on the open first-setup access
// point: firstSetup, where nothing can be forgotten).
const char* portalResultText(NetResult r, bool listLocked, bool firstSetup = false);

// A message (escaped) and a link back to the network page.
std::string renderResultBody(const char* message);

// Sent before the join starts (the phone may then lose the access point).
std::string renderJoiningBody(const char* ssid);

// The extra fields on WiFiManager's Wi-Fi form for first setup.
extern const char kFirstSetupFieldsHtml[];

}  // namespace tsync
