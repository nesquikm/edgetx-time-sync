// Copy this file to include/secrets.h (git-ignored) and fill it in.
// It is OPTIONAL: without it, use the Wi-Fi setup portal instead (README).
//
// Networks are tried in order of signal strength (WiFiMulti). Tip: add your
// phone's hotspot, then "hotspot on + radio on" syncs the clock anywhere.
#pragma once

#define TSYNC_WIFI_NETWORKS          \
  {                                  \
    {"home-network", "home-password"}, \
    {"phone-hotspot", "hotspot-password"}, \
  }

// Optional: password for the setup portal's access point (8-63 characters).
// #define TSYNC_PORTAL_PASSWORD "choose-a-password"
